import json
from time import sleep
import torch

from dftracer.python.dbg import dftracer, dft_fn as Profile
import os

print("LIB PATH", os.environ["LD_LIBRARY_PATH"])

# Delete hip_data.pfw if exists
if os.path.exists("hip_data.pfw"):
    os.remove("hip_data.pfw")

log_inst = dftracer.initialize_log(logfile="hip_data.pfw", data_dir=None, process_id=-1)

comp_dft = Profile("COMPUTE")


def check_gpu_availability():
    """Check if GPU is available and print device info"""
    print("PyTorch version:", torch.__version__)
    print("CUDA available:", torch.cuda.is_available())

    if torch.cuda.is_available():
        print("CUDA version:", torch.version.cuda)
        print("Number of GPUs:", torch.cuda.device_count())
        print("Current GPU:", torch.cuda.get_device_name(0))
        device = torch.device("cuda")
    else:
        raise RuntimeError("CUDA is not available")

    return device


@comp_dft.log
def basic_tensor_operations(device):
    """Demonstrate basic tensor operations on GPU"""
    print("\n=== Basic Tensor Operations ===")

    # Create tensors and move to GPU
    a = torch.randn(1000, 1000).to(device)
    b = torch.randn(1000, 1000).to(device)

    print(f"Tensor a device: {a.device}")
    print(f"Tensor b device: {b.device}")

    # Basic operations
    c = a + b
    d = torch.matmul(a, b)
    e = torch.sum(a, dim=1)

    print(f"Addition result shape: {c.shape}")
    print(f"Matrix multiplication result shape: {d.shape}")
    print(f"Sum along dimension 1 shape: {e.shape}")

    return a, b, c, d


if __name__ == "__main__":
    device = check_gpu_availability()
    a, b, c, d = basic_tensor_operations(device)
    sleep(2)
    log_inst.finalize()
    with open("hip_data.pfw", "r") as f:
        data = f.read()
        assert (
            "HIP_RUNTIME_API" in data or "CUDA" in data
        ), "HIP_RUNTIME_API or CUDA not found in log file"
    dispatches = 0
    for line in data.splitlines():
        line = line.strip().rstrip(",")
        if '"cat":"KERNEL_DISPATCH"' not in line:
            continue
        event = json.loads(line)
        if event.get("cat") != "KERNEL_DISPATCH":
            continue
        dispatches += 1
        name = event["name"]
        assert name, f"empty kernel name: {line}"
        assert not name[0].isdigit(), f"kernel id left in name: {name}"
        assert not name.endswith(".kd"), f".kd suffix left in name: {name}"
        assert "kernel_id" in event["args"], f"no args.kernel_id: {line}"
        assert "dispatch_id" in event["args"], f"no args.dispatch_id: {line}"
        for key in (
            "grid_x",
            "grid_y",
            "grid_z",
            "workgroup_x",
            "workgroup_y",
            "workgroup_z",
        ):
            assert event["args"].get(key, 0) > 0, f"no positive args.{key}: {line}"
    if "HIP_RUNTIME_API" in data:
        assert dispatches > 0, "HIP run traced no KERNEL_DISPATCH events"
