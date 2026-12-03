"""Build the immutable XLink Next dependency as an installed CMake package."""
import argparse
from pathlib import Path
import subprocess
PIN = "60d20e55f128695ca25a5b47bcb42e168e936283"
p = argparse.ArgumentParser()
p.add_argument("--work", type=Path, default=Path("build-sdk"))
p.add_argument("--source", type=Path)
p.add_argument("--test", action="store_true")
args = p.parse_args()
root = args.work.resolve()
root.mkdir(parents=True, exist_ok=True)
src = args.source.resolve() if args.source else root / "src"
def run(*cmd):
    subprocess.run(list(map(str, cmd)), check=True)
if not src.exists():
    run("git", "init", src)
    run("git", "-C", src, "fetch", "--depth=1", "https://github.com/X-Gen-Lab/xgen-link.git", PIN)
    run("git", "-C", src, "checkout", "--detach", "FETCH_HEAD")
if subprocess.check_output(["git", "-C", src, "rev-parse", "HEAD"], text=True).strip() != PIN:
    raise SystemExit("SDK checkout differs from pinned revision")
args_test = "ON" if args.test else "OFF"
run("cmake", "-S", src, "-B", root / "build", "-DXLINK_BUILD_WIRE=OFF", "-DXLINK_BUILD_TRANSPORT=ON",
    "-DXLINK_BUILD_TESTS=" + args_test, "-DXLINK_BUILD_EXAMPLES=" + args_test, "-DCMAKE_BUILD_TYPE=Release")
run("cmake", "--build", root / "build", "--config", "Release", "--parallel", "4")
if args.test:
    run("ctest", "--test-dir", root / "build", "-C", "Release", "--output-on-failure")
run("cmake", "--install", root / "build", "--config", "Release", "--prefix", root / "install")
print(root / "install")
