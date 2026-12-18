"""Build and run the standalone GoogleTest architecture check."""

from pathlib import Path
import subprocess

if __name__ == "__main__":
    root = Path(__file__).resolve().parents[1]
    build = root / "build-architecture"
    subprocess.run(["cmake", "-S", root, "-B", build, "-DKRUG_SERVER=OFF", "-DKRUG_CLIENT=OFF",
                    "-DBUILD_TESTING=ON"], check=True)
    subprocess.run(["cmake", "--build", build, "--target", "architecture_test", "--config", "Release"],
                   check=True)
    raise SystemExit(subprocess.call(["ctest", "--test-dir", build, "-C", "Release", "-R", "^architecture$",
                                      "--no-tests=error", "--output-on-failure"]))
