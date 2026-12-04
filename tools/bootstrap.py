"""Build and verify the locked native XLink SDK, then install it for Studio."""
import argparse
import json
from pathlib import Path
import platform
import subprocess

LOCK = Path(__file__).resolve().parents[1] / "dependencies" / "xlink.json"
sources = json.loads(LOCK.read_text(encoding="utf-8"))
sdk = sources["sdk"]
parser = argparse.ArgumentParser()
parser.add_argument("--work", type=Path, default=Path("build-sdk"))
parser.add_argument("--source", type=Path, help="existing clean checkout of the pinned SDK")
parser.add_argument("--test", action="store_true")
args = parser.parse_args()
root = args.work.resolve()
src = args.source.resolve() if args.source else root / "src"
root.mkdir(parents=True, exist_ok=True)


def run(*cmd):
    subprocess.run(list(map(str, cmd)), check=True)


if not src.exists() and not args.source:
    run("git", "init", src)
    run("git", "-C", src, "fetch", "--no-tags", "--depth=1", sources["repository"], sdk["commit"])
    run("git", "-C", src, "checkout", "--detach", sdk["commit"])

head = subprocess.check_output(["git", "-C", src, "rev-parse", "HEAD"], text=True).strip()
if head != sdk["commit"]:
    raise SystemExit(f"Expected XLink {sdk['commit']}, found {head}. Use --work with a new directory.")
if subprocess.check_output(["git", "-C", src, "status", "--porcelain", "--untracked-files=no"]):
    raise SystemExit("Pinned SDK has modified tracked files.")

# The payload generator is an archived build tool. Keep its Git object available
# for offline use without checking out or compiling the historical runtime.
generator = sources["payload_generator"]
generator_path = f"{generator['commit']}:{generator['path']}"
if subprocess.run(["git", "-C", src, "cat-file", "-e", generator_path],
                  stderr=subprocess.DEVNULL).returncode:
    run("git", "-C", src, "fetch", "--no-tags", "--depth=1", sources["repository"],
        f"{generator['commit']}:refs/studio-tools/payload-idl")

build = root / "build"
install = root / "install"
modules = ("CODEC", "TRANSPORT", "MESSAGING", "NETWORK", "GATEWAY", "TIME", "SECURITY", "MANAGEMENT")
on_test = "ON" if args.test else "OFF"
on_linux = "ON" if platform.system() == "Linux" else "OFF"
options = [f"-DXLINK_BUILD_{module}=ON" for module in modules]
run("cmake", "-S", src, "-B", build, *options, f"-DXLINK_BUILD_SECURITY_LINUX={on_linux}",
    f"-DXLINK_BUILD_TESTS={on_test}", f"-DXLINK_BUILD_EXAMPLES={on_test}",
    *(["-DXLINK_TEST_GTEST=ON"] if args.test else []),
    "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_INSTALL_PREFIX={install}")
run("cmake", "--build", build, "--config", "Release", "--parallel", "4")
if args.test:
    run("ctest", "--test-dir", build, "-C", "Release", "--output-on-failure")
run("cmake", "--install", build, "--config", "Release")
files = (build / "install_manifest.txt").read_text(encoding="utf-8").splitlines()
config, = (Path(p) for p in files if Path(p).name == "XLinkConfig.cmake")
config.with_name("StudioSdkSource.json").write_text(json.dumps(sdk) + "\n", encoding="utf-8")
print(install)
