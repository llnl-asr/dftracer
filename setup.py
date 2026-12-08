import os
import shlex
import pathlib
import shutil
import site
import subprocess
import sys
from pathlib import Path

from setuptools import Extension, find_namespace_packages, find_packages, setup
from setuptools.command.build_ext import build_ext
from setuptools.command.install import install
from setuptools_scm import ScmVersion

# Convert distutils Windows platform specifiers to CMake -A arguments
PLAT_TO_CMAKE = {
    "win32": "Win32",
    "win-amd64": "x64",
    "win-arm32": "ARM",
    "win-arm64": "ARM64",
}


def myversion_func(version: ScmVersion) -> str:
    """Version a commit as the tag it follows, plus its distance from it.

    An exact tag gives 2.1.1; N commits later gives 2.1.1.postN.dev0. The
    .postN orders the build after the tag and the .dev0 keeps it a pre-release,
    so only `pip install --pre` reaches a develop build. setuptools-scm's own
    "post-release" scheme appends .post0 to a tagged commit.
    """
    from setuptools_scm.version import only_version

    if version.distance and version.distance > 0:
        return version.format_next_version(
            only_version, fmt="{tag}.post{distance}.dev0"
        )
    return version.format_next_version(only_version, fmt="{tag}")


def published_version() -> "str | None":
    """The version of this build if it is one that is on PyPI, else None.

    CI sets SETUPTOOLS_SCM_PRETEND_VERSION for the prerelease builds. An sdist
    (no .git) is a published one, and so is a release tag. A develop checkout
    gives <tag>.postN.dev0, which may not be on PyPI.
    """
    pretend = os.environ.get("SETUPTOOLS_SCM_PRETEND_VERSION")
    if pretend:
        return pretend
    here = Path(__file__).resolve().parent
    if not (here / ".git").exists():
        pkg_info = here / "PKG-INFO"
        if pkg_info.exists():
            for line in pkg_info.read_text().splitlines():
                if line.startswith("Version: "):
                    version = line.split(": ", 1)[1].strip()
                    return None if ".dev" in version else version
        return None
    from setuptools_scm import get_version

    version = get_version(root=str(here), version_scheme=myversion_func,
                          local_scheme="no-local-version",
                          git_describe_command="git describe --dirty --tags "
                          "--long --match v*")
    return None if ".dev" in version else version


def extras_require() -> dict:
    """The extras. A published build pins dftracer-modules to its own version.

    Unpinned, pip pairs a prerelease dftracer with the latest stable
    dftracer-modules, whose variants compose then rebuilds as stale.
    """
    published = published_version()
    modules = f"dftracer-modules=={published}" if published else "dftracer-modules"
    return {
        "test": ["pytest>=6.0"],
        "modules": [modules],
        "dfanalyzer": ["dftracer-analyzer>=0.0.5"],
        "dfanalyzer_old": [
            "seaborn>=0.13.2",
            "bokeh>=2.4.2",
            "pybind11",
            "pandas>=2.0.3",
            "dask>=2023.5.0",
            "distributed",
            "numpy>=1.24.3",
            "pyarrow>=12.0.1",
            "rich>=13.6.0",
            "python-intervals>=1.10.0.post1",
            "matplotlib>=3.7.3",
        ],
        "dynamo": ["torch>=2.5.1"],
    }


# A CMakeExtension needs a sourcedir instead of a file list.
# The name must be the _single_ output extension from the CMake build.
# If you need multiple extensions, see scikit-build.
class CMakeExtension(Extension):
    def __init__(self, name: str, sourcedir: str = "") -> None:
        super().__init__(name, sources=[])
        self.sourcedir = os.fspath(Path(sourcedir).resolve())


def split_cmake_args(value):
    """Split DFTRACER_CMAKE_ARGS into individual cmake arguments.

    The variable is written both ways in this repo, so both are accepted:
    the CI workflows and autobuild.sh separate flags with semicolons, while
    scripts/wheel/build_wheels.sh builds DEPS_CMAKE_ARGS with spaces.

    Splitting on only one of them silently swallows every flag after the
    first, because cmake takes the whole string as one -D value. That is how
    -DDFTRACER_ENABLE_PAPI_TRACING=ON failed to reach cmake in the CI job, and
    how -DCMAKE_PREFIX_PATH swallowed the -D<pkg>_DIR flags in the wheel job.

    shlex keeps a quoted value with spaces in it intact, e.g.
    -DCMAKE_CXX_FLAGS="-g -O2". A semicolon inside a cmake list value is not
    supported, which matches how autobuild.sh has always treated this
    variable.
    """
    return [item for item in shlex.split(value.replace(";", " ")) if item]


def write_compose_hashes(source_dir, install_prefix, build_dir):
    """Record the core's source and interface hashes in the installed compose
    tree (tools/ci/source_hash.py), so dftracer-compose links only module
    archives built against the same core headers and knows when a prebuilt
    core matches this source. The brahma commit is the build's, as
    tools/ci/build-module.sh passes it, or the pinned one."""
    tool = Path(source_dir) / "tools" / "ci" / "source_hash.py"
    for libdir in ("lib64", "lib"):
        core = Path(install_prefix) / libdir / "dftracer" / "compose" / "core"
        if core.is_dir() and tool.exists():
            break
    else:
        return
    compiler = os.environ.get("CXX", "c++")
    core_args = ["core", "--compiler", compiler]
    cache = Path(build_dir) / "CMakeCache.txt"
    if cache.exists():
        for line in cache.read_text().splitlines():
            if line.startswith("DFTRACER_BRAHMA_GIT_TAG:"):
                tag = line.split("=", 1)[1].strip()
                if tag:
                    core_args += ["--brahma", tag]
                break
    for name, args in (("interface_hash", ["interface"]), ("source_hash", core_args)):
        proc = subprocess.run(
            [sys.executable, str(tool), str(source_dir), *args],
            capture_output=True, text=True,
        )
        if proc.returncode != 0:
            # Show why: capture_output would otherwise swallow the tool's error.
            sys.stderr.write(proc.stderr)
            raise subprocess.CalledProcessError(proc.returncode, proc.args,
                                                proc.stdout, proc.stderr)
        (core / name).write_text(proc.stdout.strip() + "\n")


def write_preload_config(build_dir, package_dir, install_prefix, external_install=False):
    """Record CMake's actual library location for the Python path helper."""
    cache = {}
    for line in (Path(build_dir) / "CMakeCache.txt").read_text().splitlines():
        if line.startswith(("CMAKE_INSTALL_LIBDIR:", "CMAKE_INSTALL_PREFIX:")):
            key, value = line.split("=", 1)
            cache[key.split(":", 1)[0]] = value
    configured_prefix = Path(cache.get("CMAKE_INSTALL_PREFIX", install_prefix)).resolve()
    library_dir = Path(cache.get("CMAKE_INSTALL_LIBDIR") or "lib")
    # Wheels keep package-relative paths. Editable/external installations and
    # prefixes overridden through DFTRACER_CMAKE_ARGS need their actual prefix.
    if not library_dir.is_absolute() and (
        external_install or configured_prefix != Path(install_prefix).resolve()
    ):
        library_dir = configured_prefix / library_dir
    package_dir = Path(package_dir)
    package_dir.mkdir(parents=True, exist_ok=True)
    (package_dir / "_preload_config.py").write_text(
        f"# Generated by setup.py.\nLIBRARY_DIR = {str(library_dir)!r}\n"
    )


class CMakeBuild(build_ext):
    def build_extension(self, ext: CMakeExtension) -> None:
        # Check if we should only install dependencies
        install_deps_only = os.getenv("DFTRACER_INSTALL_DEPS_ONLY", "0") == "1"

        is_wheel = os.getenv("DFTRACER_WHEEL", "0") == "1"
        cmake_args = []
        from distutils.sysconfig import get_python_lib

        project_dir = Path.cwd()
        # Must be in this form due to bug in .resolve() only fixed in Python 3.10+
        ext_fullpath = project_dir / self.get_ext_fullpath(ext.name)
        extdir = ext_fullpath.parent.parent.resolve()
        sourcedir = extdir.parent.resolve()
        print(f"{extdir}")
        install_prefix = f"{get_python_lib()}/dftracer"
        if "DFT_LOGGER_USER" in os.environ:
            install_prefix = f"{site.USER_SITE}/dftracer"
            # cmake_args += [f"-DUSER_INSTALL=ON"]
        if "DFTRACER_INSTALL_DIR" in os.environ:
            install_prefix = os.environ["DFTRACER_INSTALL_DIR"]

        python_site = extdir

        if is_wheel:
            install_prefix = f"{extdir}/dftracer"

        if "DFTRACER_PYTHON_SITE" in os.environ:
            python_site = os.environ["DFTRACER_PYTHON_SITE"]

        # Use the active interpreter path as-is so venv shims are preserved.
        configured_python_exe = os.path.abspath(sys.executable)
        print(f"Using DFTRACER_PYTHON_EXE={configured_python_exe}")

        dependency_cmake_dir = Path(install_prefix) / "lib64" / "cmake"
        dependency_package_dirs = {
            "cpp-logger_DIR": dependency_cmake_dir / "cpp-logger",
            "brahma_DIR": dependency_cmake_dir / "brahma",
            "gotcha_DIR": dependency_cmake_dir / "gotcha",
            "libuv_DIR": dependency_cmake_dir / "libuv",
        }

        # if "DFTRACER_BUILD_DEPENDENCIES" not in os.environ or os.environ['DFTRACER_BUILD_DEPENDENCIES'] == "1":
        #     dependency_file = open(f"{project_dir}/dependency/cpp.requirements.txt", 'r')
        #     dependencies = dependency_file.readlines()
        #     for dependency in dependencies:
        #         parts = dependency.split(",")
        #         clone_dir = f"{project_dir}/dependency/{parts[0]}"
        #         need_install = parts[3]
        #         print(f"Installing {parts[0]} into {install_prefix}")
        #         os.system(f"bash {project_dir}/dependency/install_dependency.sh {parts[1]} {clone_dir} {install_prefix} {parts[2]} {need_install} {parts[4]} {parts[5]}")

        import pybind11 as py

        py_cmake_dir = py.get_cmake_dir()
        # py_cmake_dir = os.popen('python3 -c " import pybind11 as py; print(py.get_cmake_dir())"').read() #python("-c", "import pybind11 as py; print(py.get_cmake_dir())", output=str).strip()

        # Using this requires trailing slash for auto-detection & inclusion of
        # auxiliary "native" libs
        build_type = os.environ.get(
            "DFTRACER_BUILD_TYPE", "Release"
        )  # Setting this to release causes memory issues with GCC-13.
        cmake_args += [f"-DCMAKE_BUILD_TYPE={build_type}"]
        enable_ftracing = os.environ.get("DFTRACER_ENABLE_FTRACING", "OFF")
        cmake_args += [f"-DDFTRACER_ENABLE_FTRACING={enable_ftracing}"]
        enable_hip_tracing = os.environ.get("DFTRACER_ENABLE_HIP_TRACING", "OFF")
        cmake_args += [f"-DDFTRACER_ENABLE_HIP_TRACING={enable_hip_tracing}"]
        enable_cuda_tracing = os.environ.get("DFTRACER_ENABLE_CUDA_TRACING", "OFF")
        cmake_args += [f"-DDFTRACER_ENABLE_CUDA_TRACING={enable_cuda_tracing}"]
        # Optional explicit CUDA toolkit root; empty means CMake auto-detects.
        cuda_path = os.environ.get("DFTRACER_CUDA_PATH", "")
        if cuda_path:
            cmake_args += [f"-DDFTRACER_CUDA_PATH={cuda_path}"]
        enable_mpi = os.environ.get("DFTRACER_ENABLE_MPI", "OFF")
        cmake_args += [f"-DDFTRACER_ENABLE_MPI={enable_mpi}"]
        enable_hdf5 = os.environ.get("DFTRACER_ENABLE_HDF5", "OFF")
        cmake_args += [f"-DDFTRACER_ENABLE_HDF5={enable_hdf5}"]
        enable_papi = os.environ.get("DFTRACER_ENABLE_PAPI_TRACING", "OFF")
        cmake_args += [f"-DDFTRACER_ENABLE_PAPI_TRACING={enable_papi}"]
        enable_variorum = os.environ.get("DFTRACER_ENABLE_VARIORUM", "OFF")
        cmake_args += [f"-DDFTRACER_ENABLE_VARIORUM={enable_variorum}"]
        build_variorum = os.environ.get("DFTRACER_BUILD_VARIORUM", "AUTO")
        cmake_args += [f"-DDFTRACER_BUILD_VARIORUM={build_variorum}"]
        build_papi = os.environ.get("DFTRACER_BUILD_PAPI", "AUTO")
        cmake_args += [f"-DDFTRACER_BUILD_PAPI={build_papi}"]
        generate_interfaces = os.environ.get("DFTRACER_GENERATE_INTERFACES", "OFF")
        cmake_args += [f"-DDFTRACER_GENERATE_INTERFACES={generate_interfaces}"]
        disable_hwloc = os.environ.get("DFTRACER_DISABLE_HWLOC", "ON")
        cmake_args += [f"-DDFTRACER_DISABLE_HWLOC={disable_hwloc}"]
        cmake_args += [f"-DDFTRACER_PYTHON_EXE={configured_python_exe}"]
        cmake_args += [f"-DDFTRACER_PYTHON_SITE={python_site}"]
        cmake_args += [f"-DCMAKE_INSTALL_PREFIX={install_prefix}"]
        automatic_detection = os.environ.get("DFTRACER_ENABLE_DYNAMIC_DETECTION", "OFF")
        cmake_args += [f"-DDFTRACER_ENABLE_DYNAMIC_DETECTION={automatic_detection}"]
        cmake_args += [
            f"-DCMAKE_PREFIX_PATH={install_prefix}",
            f"-Dpybind11_DIR={py_cmake_dir}",
        ]
        for package_name, package_dir in dependency_package_dirs.items():
            cmake_args += [f"-D{package_name}={package_dir}"]
        cmake_args += ["-DPYBIND11_FINDPYTHON=ON"]
        cmake_args += ["-DDFTRACER_BUILD_PYTHON_BINDINGS=ON"]
        # Test related flags

        enable_tests = os.environ.get("DFTRACER_ENABLE_TESTS", "OFF")
        cmake_args += [f"-DDFTRACER_ENABLE_TESTS={enable_tests}"]
        enable_dlio_tests = os.environ.get(
            "DFTRACER_ENABLE_DLIO_BENCHMARK_TESTS", "OFF"
        )
        cmake_args += [f"-DDFTRACER_ENABLE_DLIO_BENCHMARK_TESTS={enable_dlio_tests}"]
        enable_dlio_tests = os.environ.get("DFTRACER_ENABLE_PAPER_TESTS", "OFF")
        cmake_args += [f"-DDFTRACER_ENABLE_PAPER_TESTS={enable_dlio_tests}"]

        test_ld_library_path = os.environ.get("DFTRACER_TEST_LD_LIBRARY_PATH", "")
        cmake_args += [f"-DDFTRACER_TEST_LD_LIBRARY_PATH={test_ld_library_path}"]

        # CMake lets you override the generator - we need to check this.
        # Can be set with Conda-Build, for example.
        cmake_generator = os.environ.get("CMAKE_GENERATOR", "")

        # Set Python_EXECUTABLE instead if you use PYBIND11_FINDPYTHON
        # EXAMPLE_VERSION_INFO shows you how to pass a value into the C++ code
        # from Python.

        #    f"-DCMAKE_LIBRARY_OUTPUT_DIRECTORY={extdir}/lib",
        #    f"-DPYTHON_EXECUTABLE={sys.executable}",
        #    f"-DCMAKE_BUILD_TYPE={cfg}",  # not used on MSVC, but no harm
        # ]
        build_args = []
        # Adding CMake arguments set as environment variable
        # (needed e.g. to build for ARM OSx on conda-forge)

        # In this example, we pass in the version to C++. You might not need to.
        cmake_args += [f"-DEXAMPLE_VERSION_INFO={self.distribution.get_version()}"]
        if "DFTRACER_CMAKE_ARGS" in os.environ:
            cmake_args += split_cmake_args(os.environ["DFTRACER_CMAKE_ARGS"])

        # Use CMake's generator-agnostic parallel flag and default to all cores.
        parallel_jobs = (
            os.environ.get("JOBS")
            or os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL")
            or str(max(1, (os.cpu_count() or 1)))
        )
        build_args += ["--parallel", str(parallel_jobs)]

        build_temp = Path(self.build_temp) / ext.name
        if not build_temp.exists():
            build_temp.mkdir(parents=True)
        else:
            # Re-installs reuse the same build directory. Clear the CMake cache so
            # find_package does not keep resolving dependencies from a previously
            # installed dftracer tree in site-packages.
            cmake_cache = build_temp / "CMakeCache.txt"
            cmake_files = build_temp / "CMakeFiles"
            if cmake_cache.exists():
                cmake_cache.unlink()
            if cmake_files.exists():
                shutil.rmtree(cmake_files)
        print("cmake", ext.sourcedir, cmake_args)

        if (
            "DFTRACER_BUILD_DEPENDENCIES" not in os.environ
            or os.environ["DFTRACER_BUILD_DEPENDENCIES"] == "1"
        ):
            print("Installing dependencies.")
            install_cmake_args = cmake_args
            install_cmake_args += ["-DDFTRACER_INSTALL_DEPENDENCIES=ON"]

            subprocess.run(
                ["cmake", ext.sourcedir, *install_cmake_args],
                cwd=build_temp,
                check=True,
            )
            subprocess.run(
                ["cmake", "--build", ".", *build_args], cwd=build_temp, check=True
            )
        cmake_args += ["-DDFTRACER_INSTALL_DEPENDENCIES=OFF"]

        # If only installing dependencies, stop here
        if install_deps_only:
            print("Dependencies installed successfully. Skipping DFTracer build.")
            return

        # link correct depedencies
        cmake_args += [
            f"-Dyaml-cpp_DIR={install_prefix}",
            f"-Dpybind11_DIR={py_cmake_dir}",
        ]

        if "DFTRACER_CMAKE_ARGS" in os.environ:
            cmake_args += split_cmake_args(os.environ["DFTRACER_CMAKE_ARGS"])

        subprocess.run(
            ["cmake", ext.sourcedir, *cmake_args], cwd=build_temp, check=True
        )
        subprocess.run(
            ["cmake", "--build", ".", *build_args], cwd=build_temp, check=True
        )
        subprocess.run(["cmake", "--install", "."], cwd=build_temp, check=True)
        write_compose_hashes(ext.sourcedir, install_prefix, build_temp)

        package_dir = extdir / "dftracer"
        editable = self.inplace or getattr(self, "editable_mode", False)
        if editable:
            package_dir = self.get_finalized_command("build_py").get_package_dir("dftracer")
        write_preload_config(
            build_temp, package_dir, install_prefix,
            external_install=editable or (not is_wheel and "DFTRACER_INSTALL_DIR" in os.environ),
        )


# The information here can also be placed in setup.cfg - better separation of
# logic and declaration, and simpler if you include description/version in a file.
setup(
    name="dftracer",
    use_scm_version={"version_scheme": myversion_func},
    packages=find_packages(where="python") + find_packages(where="dfanalyzer_old"),
    package_dir={"": "python", "dfanalyzer_old": "dfanalyzer_old"},
    ext_modules=[
        CMakeExtension("dftracer.dftracer"),
        CMakeExtension("dftracer.dftracer_dbg"),
    ],
    cmdclass={"build_ext": CMakeBuild},
    extras_require=extras_require(),
    zip_safe=False,
)
