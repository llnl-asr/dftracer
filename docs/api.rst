======================
DFTracer APIs
======================

In this document, we detail how to use DFTracer APIs for languages.
Please refer to `chrome tracing document`_ for definition on ``cat``, ``name``, and ``event``.

----------

----------------------------------------
Modes of DFTracer
----------------------------------------

The DFTracer can be used in three main modes.

1. APP MODE: In this mode, the application can use function/region level API's to profile application codes.
2. PRELOAD MODE: In this mode, the application can transparently load up DFTracer to profile POSIX or STDIO calls.
3. HYBRID MODE: In this mode, application can use both APP and PRELOAD Mode to perform I/O from all dynamically spawned processes and function profiling from application.

----------------------------------------
Configurations of DFTracer
----------------------------------------

DFTracer can be configured through ENV variables and YAML file.
The ENV variables would override any yaml configurations provided.

YAML configuration supported. WE need to set DFTRACER_CONFIGURATION ENV variable for YAML to load.

.. code-block:: yaml

    # contents of conf.yaml

    enable: True        # Enable DFTracer (default False).
    profiler:
      init: FUNCTION    # DFTracer Mode FUNCTION/PRELOAD (default FUNCTION). For Hybrid use PRELOAD mode.
      log_file: trace   # PATH To log file. In this case process id and app name is appended to file.
      data_dirs: ./data # Colon separated paths that will be traced for I/O accesses by profiler. For tracing all directories use the string "all" (not recommended).
      log_level: DEBUG  # Logging level within DFTracer ERROR/WARN/INFO/DEBUG (default ERROR).
      libuv_threads: 1  # Number of libuv worker threads for dftracer_service (default 1)
      time_metric: US   # Time scale used for event timestamps US/NS/MS/SEC (default US).
    gotcha:
      priority: 1       # PRIORITY of DFTracer in GOTCHA (default: True).
    features:
      core_affinity: True # Include core affinity (default True).
      fs_metadata: True   # Write FS records at finalize: per mount (fs type, capacity, options), directory and file (Lustre layout/OSTs) (default True).
      io:
        enable: True    # Enable automatic binding of all I/O calls (default True).
        posix: True     # Enable automatic binding of POSIX I/O calls (default True).
        stdio: True     # Enable automatic binding of STDIO I/O calls (default True).
      tid: True         # Enable tracing of thread ids (default True).
      min_duration_ns: 0 # Skip events shorter than this many ns; 0 traces every event (default 0).

ENV Variables supported

Variables of type INT that act as switches accept ``1``, ``true``, ``on`` or ``yes`` (any case) to turn a feature on.
Any other value turns it off, where a default of 1 applies.

.. table:: section - main configuration settings using env variables
   :widths: auto

   ================================ ======  ===========================================================================
   Environment Variable             Type    Description
   ================================ ======  ===========================================================================
   DFTRACER_CONFIGURATION           STRING  PATH to the yaml configuration
   DFTRACER_ENABLE                  INT     Enable or Disable DFTracer (default 0).
   DFTRACER_INIT                    STRING  DFTracer Mode ``FUNCTION``/``PRELOAD`` (default ``FUNCTION``).
                                            For Hybrid use ``PRELOAD`` mode.
   DFTRACER_LOG_FILE                STRING  PATH To log file. In this case process id and app name is appended to file.
   DFTRACER_DATA_DIR                STRING  Colon separated paths that will be traced for I/O accesses by profiler.
                                            For tracing all directories use the string "all" (not recommended).
                                            Note: DFTRACER_DATA_DIR uses a prefix tree. If both ``/local/scratch`` and
                                            ``/local/scratch/data`` are in the list, the order matters—
                                            the last one will override the first. As a result, the first path won’t be traced.
                                            To avoid this, only use ``/local/scratch``.
   DFTRACER_SET_CORE_AFFINITY       INT     Include or exclude core affinity (default 0).
   DFTRACER_ENABLE_FS_METADATA      INT     Write ``FS`` records at finalize for the mounts, directories and files traced:
                                            file-system type, capacity, mount options and, on Lustre, MDTs, stripe layouts
                                            and OSTs (default 1). See :ref:`File System Records`.
   DFTRACER_GOTCHA_PRIORITY         INT     PRIORITY of DFTracer in GOTCHA (default: 1).
   DFTRACER_LOG_LEVEL               STRING  Logging level within DFTracer ``ERROR``/``WARN``/``INFO``/``DEBUG`` (default ``ERROR``).
   DFTRACER_TIME_METRIC             STRING  Time scale used for event timestamps ``US``/``NS``/``MS``/``SEC`` (default ``US``).
                                            Also emitted as a ``time_metric`` metadata event so it is recorded in every trace.
   DFTRACER_TSC_CLOCK               INT     Read timestamps from the CPU time-stamp counter when the kernel clock source is ``tsc`` (default: 1).
                                            Set to ``0`` to read every timestamp with ``clock_gettime(CLOCK_REALTIME)``.
                                            Set to ``2`` to use the counter on any x86 CPU without the clock source check, for tests or a CPU whose counter is known to be stable.
                                            Other CPUs always use ``clock_gettime``. With ``DFTRACER_LOG_LEVEL=INFO`` a debug build logs which clock it uses.
   DFTRACER_BIND_SIGNALS            INT     Install DFTracer signal and exception handlers (default: 0).
                                            When set to ``1``, DFTracer registers handlers for the following signals:
                                            ``SIGSEGV`` (segmentation fault), ``SIGABRT`` (abort / assertion failure),
                                            ``SIGHUP`` (hangup), ``SIGTERM`` (termination request),
                                            ``SIGINT`` (keyboard interrupt / Ctrl-C), and ``SIGUSR1`` (user-defined).
                                            A C++ ``std::terminate`` handler is also installed to catch unhandled exceptions.
                                            On any of these events, DFTracer prints a full stack trace to ``stderr``,
                                            flushes output buffers, calls ``dft_finalize()`` to flush trace data, and
                                            then re-raises the original signal so that the process exits with the
                                            correct signal-based exit status (visible to ``waitpid`` / shell ``$?``).
   DFTRACER_DISABLE_IO              INT     Disable automatic binding of all I/O calls (default: 0).
   DFTRACER_DISABLE_POSIX           INT     Disable automatic binding of POSIX I/O calls (default: 0).
   DFTRACER_DISABLE_STDIO           INT     Disable automatic binding of STDIO I/O calls (default: 0).
   DFTRACER_DISABLE_TIDS            INT     Disable tracing of thread ids (default 0).
   DFTRACER_WRITE_BUFFER_SIZE       INT     Setup the buffering size for write optimization (default 0). Note: Disabled as
                                            this won't work for AI workloads which uses ``fork`` and ``spawn`` without a clear ``exit``.
                                            Also, it does not work for workloads which uses ``exec`` and rewrite process buffer state.
   DFTRACER_TRACE_INTERVAL_MS       INT     Setup the interval for trace collection (default 10).
   DFTRACER_MIN_DURATION_NS         INT     Skip events shorter than this many ns, before they are serialized or aggregated:
                                            a skipped event is in neither the trace nor any aggregated row. The duration is
                                            compared after converting it from ``time_metric`` to ns, so with the default
                                            ``US`` a threshold below 1000 skips only events that measured 0 us. dftracer's
                                            own events are always kept. Overrides ``features.min_duration_ns`` in the YAML;
                                            reported as ``cfg.min_duration_ns`` in the ``end`` event. 0 traces every event
                                            (default 0).
   DFTRACER_LIBUV_THREADS           INT     Number of libuv worker threads for ``dftracer_service`` (default 1).
   DFTRACER_VARIORUM_LIBRARY        STRING  The ``libvariorum.so`` that ``dftracer_service`` loads for power records. Unset, it loads
                                            the one ``dftracer-compose`` built in ``<libdir>/dftracer/variorum``, else the first
                                            ``libvariorum.so`` the loader finds. See :doc:`composable_install` (default unset).
   DFTRACER_DISABLE_GPU_TEMPERATURE INT     Stop ``dftracer_service`` from writing the GPU "temperature" counter that it reads from
                                            the amdgpu hwmon sysfs files. Same as ``features.gpu_temperature.enable: false`` in the
                                            YAML. See :doc:`trace_format` (default 0).
   DFTRACER_BUILD_VARIORUM          STRING  When ``dftracer-compose`` builds Variorum for ``dftracer_service``: ``auto``, ``always``
                                            or ``never``. Read by ``dftracer-compose``, not by a traced program. See
                                            :doc:`composable_install` (default ``auto``).
   DFTRACER_GPU_COUNTERS            STRING  Comma-separated rocprofiler-sdk counters, such as ``SQ_WAVES,SQ_INSTS_VALU``, read for
                                            each kernel launch in a HIP build. Set, the HIP backend writes one ``GPU_COUNTER``
                                            event per launch and no HIP API or kernel events. The names must fit in one hardware
                                            pass. See :doc:`gpu_tracing` (default unset).
   DFTRACER_ENABLE_AGGREGATION      INT     Enable aggregation of events (default 1).
   DFTRACER_AGGREGATION_TYPE        STRING  set aggregation type FULL or SELECTIVE (default: SELECTIVE).
                                            Setting ``DFTRACER_ENABLE_AGGREGATION=1`` without a type selects FULL.
                                            If SELECTIVE has no DFTRACER_AGGREGATION_FILE, the rule ``dur < 100`` is used.
   DFTRACER_AGGREGATION_FILE        STRING  PATH to the aggregation rules file (default: empty).
   DFTRACER_PROFILE_FILE            STRING  Only in a build with ``-DDFTRACER_ENABLE_PROFILING=ON``: append the per-phase
                                            profile printed at finalize to this file as CSV
                                            (``pid,mode,phase,layer,count,total_ns,avg_ns,ns_per_event``); see
                                            :ref:`pipeline-profiling` (default unset: stderr only).
   ================================ ======  ===========================================================================

----------------------------------------
DFTracer C++ APIs
----------------------------------------

This section describes how to use DFTracer for profiling C++ application using C++ APIs.

-----

Include the DFTracer Header for C++
****************************************

In C or C++ applications, include ``dftracer/dftracer.h``.

.. code-block:: c

    #include <dftracer/dftracer.h>

Initialization of DFTracer
****************************************

To initialize DFTracer for application, applications needs to use ``DFTRACER_CPP_INIT``.
We need to pass ``log_file``, ``data directories``, and ``process id`` to be used by the profiler.
``data_dirs`` is a parameter which is a Colon ``:`` separated PATH of directories to be traced.
If users pass nullptr to log_file and data_dirs, the environment variables for these will be used.
Additionally, if users pass nullptr to process_id, then getpid() function would be used to automatically fetch process id.

.. code-block:: c

    DFTRACER_CPP_INIT(log_file, data_dirs, process_id);

Finalization of DFTracer
****************************************

Finalization call to clean DFTracer entries (Optional). If users do not call this, they have to manually add ``[`` at the start of the log file.

.. code-block:: c

    DFTRACER_CPP_FINI();

Function Profiling
****************************************

To profile a function, add the wrapper ``DFTRACER_CPP_FUNCTION`` at the start of the function

.. code-block:: c

    void foo() {
      DFTRACER_CPP_FUNCTION();
      sleep(1);
    } // DFTRACER_CPP_FUNCTION ends here.

Region Level Profiling for Code blocks
****************************************

To profile a block of code which has a scope using ``{ .... }``, we can use ``DFTRACER_CPP_REGION(<NAME>)``.
The name of the region should unique within the scope of the function/code block.

.. code-block:: c

    void foo() {
      DFTRACER_CPP_FUNCTION();
      sleep(1);
      {
        DFTRACER_CPP_REGION(CUSTOM);
        sleep(1);

      } // DFTRACER_CPP_REGION ends here implicitly
    } // DFTRACER_CPP_FUNCTION ends here.

Region Level Profiling for lines of code
****************************************

To profile a specific set of lines within your code, use the ``DFTRACER_CPP_REGION_<START/END>`` APIs.
The ``START`` and ``END`` calls should be in the same scope of the function.

.. code-block:: c

    void foo() {
      DFTRACER_CPP_FUNCTION();
      sleep(1);
      {
        DFTRACER_CPP_REGION(CUSTOM);
        sleep(1);
        DFTRACER_CPP_REGION_START(CUSTOM_BLOCK);
        sleep(1);
        DFTRACER_CPP_REGION_END(CUSTOM_BLOCK); // CUSTOM_BLOCK started by DFTRACER_CPP_REGION_START ends
      } // DFTRACER_CPP_REGION ends here implicitly
    } // DFTRACER_CPP_FUNCTION ends here.

---------------------
DFTracer C APIs
---------------------

This section describes how to use DFTracer for profiling C application using C APIs.

-----

Include the DFTracer Header for C
****************************************

In C application, include ``dftracer/dftracer.h``.

.. code-block:: c

    #include <dftracer/dftracer.h>

Initialization of DFTracer
****************************************

To initialize DFTracer for application, applications needs to use ``DFTRACER_C_INIT``.
We need to pass ``log_file``, ``data directories``, and ``process id`` to be used by the profiler.
``data_dirs`` is a parameter which is a Colon ``:`` separated PATH of directories to be traced.
If users pass NULL to log_file and data_dirs, the environment variables for these will be used.
Additionally, if users pass NULL to process_id, then getpid() function would be used to automatically fetch process id.

.. code-block:: c

    DFTRACER_C_INIT(log_file, data_dirs, process_id);

``DFTRACER_C_INIT_NO_BIND`` takes the same arguments but intercepts no I/O library, so only the regions and functions the program marks are traced.
Only an empty trace file (0 bytes) is deleted at finalization.
A forked child does not write the C API regions that its parent had open at the fork, also when it ends them, because the parent writes them.
The child may call ``finalize_region`` or ``finalize_region_at`` on such a ``DFTracerData`` handle but must not call any ``update_metadata_*`` function on it, because another thread of the parent may have been updating it at the fork.
A C++ ``DFTracer`` object that is still in scope in the child is written by both processes, so no thread of the parent may update it during the fork.
Values that describe the whole run, such as the input size, go in the ``app`` object of the trace's ``end`` record with ``set_app_metadata_int``, ``set_app_metadata_double`` or ``set_app_metadata_string``.
``mark_used(name)`` adds ``name`` to the ``used`` object of that record.
A call to any of these before init does nothing.

.. code-block:: c

    DFTRACER_C_INIT_NO_BIND(log_file, data_dirs, process_id);

Finalization of DFTracer
****************************************

Finalization call to clean DFTracer entries (Optional). If users do not call this, they have to manually add ``[`` at the start of the log file.

.. code-block:: c

    DFTRACER_C_FINI();

Several libraries in one process
****************************************

Several libraries in one process can each call init and finalize, and they share one running DFTracer.
Each ``initialize_main``, ``initialize_no_bind`` or Python ``initialize`` call takes a reference, and each ``finalize`` call drops one.
Only the last ``finalize`` stops tracing and writes the C regions that are still open, so the events of the libraries that still hold DFTracer are kept.
An init that joins a running DFTracer keeps the log file, data directories and mode of the first init, and prints a warning to stderr if it asked for others.
DFTracer cannot start again after the last ``finalize``.
So each library calls init once when it loads and ``finalize`` once when it unloads.
A library that calls init and ``finalize`` on each call can drop the count to zero between two calls, and then tracing stops for the rest of the process.
Under ``LD_PRELOAD`` with ``DFTRACER_INIT=PRELOAD``, preload holds a reference too, so the ``finalize`` of an app or of Python does not stop tracing, and tracing stops when the process ends.
The C regions still open when the process ends are not written, as before.
A forked child gets the references of its parent, so it records until it calls ``finalize`` as many times as the parent had references, or until it exits.
A child started with ``spawn`` or ``exec`` takes its own references.
``dftracer_is_active()``, or ``is_active()`` in Python, returns 1 while DFTracer records events, so a library can record into a DFTracer that another library started without an init of its own.
The last ``finalize`` frees the C regions still open, so a library that records without a reference must not run while another thread can call that ``finalize``; otherwise it takes a reference with an init of its own.
A library must end its regions before it unloads, because a region keeps pointers to its name and category.
The header defines ``DFTRACER_HAS_SHARED_INIT`` when these rules apply.

.. code-block:: c

    #ifdef DFTRACER_HAS_SHARED_INIT
    if (dftracer_is_active()) { /* record regions */ }
    #endif

Function Profiling
****************************************

To profile a function, add the wrapper ``DFTRACER_C_FUNCTION_START`` at the start of the function and
``DFTRACER_C_FUNCTION_END`` at the end of the function.

.. code-block:: c

    void foo() {
      DFTRACER_C_FUNCTION_START();
      sleep(1);
      if (<CONDITION>) {
        DFTRACER_C_FUNCTION_END();
        return; // Define DFTRACER_C_FUNCTION_END on every branch
      }
      DFTRACER_C_FUNCTION_END(); // Define DFTRACER_C_FUNCTION_END on every branch
    }

.. attention::

    For capturing all code branches, every return statement should have a corresponding ``DFTRACER_C_FUNCTION_END`` block within the function.

Region Level Profiling for lines of code
****************************************

To profile a specific set of lines within your code, use the ``DFTRACER_C_REGION_<START/END>`` APIs.
The ``START`` and ``END`` calls should be in the same scope of the function.
The name passed to the function should be unique in every scope.

.. code-block:: c

    void foo() {
      DFTRACER_C_FUNCTION_START();
      sleep(1);
      DFTRACER_C_REGION_START(CUSTOM);
      sleep(1);
      DFTRACER_C_REGION_END(CUSTOM); // END region CUSTOM.
      DFTRACER_C_FUNCTION_END(); // END FUNCTION foo.
    }

Regions with explicit times
****************************************

A tool that builds events after the fact, such as from the samples of a sampling profiler, gives each region its own start and end time.
``dftracer_get_time()`` returns the time now in trace time units (``DFTRACER_TIME_METRIC``), the unit of an event's ``ts`` and ``dur``.
It returns 0 when tracing is off.
``initialize_typed_region_at`` opens a region of an event type (``C_APP`` when the type is ``NULL``) at a given start time.
``finalize_region_at`` ends it at a given end time and writes it.
Set tags with the ``update_metadata_*`` calls between the two.
``update_metadata_string`` keeps the string by pointer until the region ends, so give a buffer that you reuse to ``update_metadata_string_copy``, which stores a copy.

.. code-block:: c

    static const struct DFTracerEventType R_CALL = {"R", DFTRACER_TRACE_TYPE_R, DF_DATA_EVENT, 0};
    TimeResolution t0 = dftracer_get_time();
    /* ... later, from the recorded samples ... */
    struct DFTracerData* outer = initialize_typed_region_at("f", &R_CALL, t0);
    struct DFTracerData* inner = initialize_typed_region_at("g", &R_CALL, t0 + 10);
    update_metadata_string(inner, "file", "script.R");
    finalize_region_at(outer, t0 + 100);
    finalize_region_at(inner, t0 + 50);

Such regions can be opened and closed in any order, because each one is written with its own times when it ends.
An end time before the start time gives a duration of 0.
With ``DFTRACER_ENABLE_AGGREGATION``, short events of an aggregatable type are folded into rows per time interval and lose their own times, so the example type sets ``aggregatable`` to 0.
For an aggregatable type, an event that ends after the rows of its interval were written adds a second row for that interval.
``finalize_region`` also ends such a region, at the time now.
In C++, the same is ``DFTracer(name, event_type, start)`` and ``finalize_at(end)``.

----------------------------------------
DFTracer C/C++ Function Profiling using GCC
----------------------------------------

GCC supports function level tracing using ``-finstrument-functions``.
DFTracer allows application to compile with ``-g -finstrument-functions -Wl,-E -fvisibility=default``.
If the applications are using cmake, they can find_package and then use the CMAKE Variable `DFTRACER_FUNCTION_FLAGS` for compile flags.
This can be applied globally or on a target.

Internally DFTracer uses ``dladdr`` to resolve symbol names which work for shared libraries.
For executables or binaries, we store the address and the name which can be used to derive the function name at analysis time.
This can be done using ``nm -D`` or ``readelf -S`` utilities.

-------------------------
DFTracer Python APIs
-------------------------

This section describes how to use DFTracer for profiling python applications.

-----

Include the DFTracer module
****************************************

In C application, include ``dftracer/dftracer.h``.

.. code-block:: python

    from dftracer.python import dftracer

Initialization of DFTracer
****************************************

To initialize DFTracer for application, applications needs to use ``dftracer.initialize_log``.
We need to pass ``log_file``, ``data directories``, and ``process id`` to be used by the profiler.
``data_dir`` is a parameter which is a Colon ``:`` separated PATH of directories to be traced.
If users pass None to log_file and data_dirs, the environment variables for these will be used.
Additionally, if users pass -1 to process_id, then getpid() function would be used to automatically fetch process id.

.. code-block:: python

    dft_logger = dftracer.initialize_log(logfile, data_dir, process_id)

Finalization of DFTracer
****************************************

Finalization call to clean DFTracer entries (Optional). If users do not call this, they have to manually add ``[`` at the start of the log file.

.. code-block:: python

    dft_logger.finalize()

.. _dft_fn:

Function decorator style profiling
****************************************

With python applications, developers can use decorator provided within dftracer to tag functions that need to be profiled.
To use the function decorators, they can be initialized in place or globally to reuse within many functions.
The ``dft_fn`` is the decorator for the application.
It takes two arguments: 1) ``cat`` represents the category for the event and 2) an optional ``name`` represents the name of the event.
In general, the name of the event can be automatically loaded by the function during decoration as well.

.. code-block:: python

    from dftracer.python import dft_fn
    dft_fn = dft_fn("COMPUTE")

    @dft_fn.log
    def log_events(index):
        sleep(1)

For logging ``__init__`` function within a class, applications can use ``log_init`` function.

.. code-block:: python

    from dftracer.python import dft_fn
    dft_fn = dft_fn("COMPUTE")

    class Test:
        @dft_fn.log_init
        def __init__(self):
            sleep(1)

        @dft_fn.log
        def log_events(self, index):
            sleep(1)

For logging ``@staticmethod`` function within a class, applications can use ``log_static`` function.

Iteration/Loop Profiling
****************************************

For logging every block within a loop, we have an ``dft_fn.iter`` which takes a generator function and wraps around the element yield block.

.. code-block:: python

    from dftracer.python import dft_fn
    dft_fn = dft_fn("COMPUTE")

    for batch in dft_fn.iter(loader.next()):
        sleep(1)

Context style Profiling
****************************************

We can also profile a block of code using Python's context managers using ``dft_fn``.

.. code-block:: python

    from dftracer.python import dft_fn
    with dft_fn(cat="block", name="step") as dft:
        sleep(1)
        dft.update(step=1)

Custom Profiling
****************************************

Lastly, users can use specific logger entries to log events within their application.
In general this should be only used when other cases cannot be applied.

.. code-block:: python

    from dftracer.python import dftracer
    dft_logger = dftracer.initialize_log(logfile, data_dir, process_id)
    start = dft_logger.get_time()
    sleep(1)
    end = dft_logger.get_time()
    dft_logger.log_event(name="test", cat="cat2", start, end - start, int_args=args)

.. _`chrome tracing document`: https://docs.google.com/document/d/1CvAClvFfyA5R-PhYUmn5OOQtYMH4h6I0nSsKchNAySU/preview#heading=h.yr4qxyxotyw
.. _symbol: https://refspecs.linuxfoundation.org/LSB_3.0.0/LSB-PDA/LSB-PDA.junk/symversion.html
