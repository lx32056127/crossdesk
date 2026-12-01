"""Stage the native CLI, private Node runtime, MCP application and ADB for this host."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from urllib.request import Request, urlopen
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
GOOGLE = "https://dl.google.com/android/repository/platform-tools_r36.0.0-{}.zip"
ARCHIVES = {
    "linux": (GOOGLE.format("linux"), "0ead642c943ffe79701fccca8f5f1c69c4ce4f43df2eefee553f6ccb27cbfbe8"),
    "darwin": (GOOGLE.format("darwin"), "d3e9fa1df3345cf728586908426615a60863d2632f73f1ce14f0f1349ef000fd"),
    "win32": (GOOGLE.format("win"), "12c2841f354e92a0eb2fd7bf6f0f9bf8538abce7bd6b060ac8349d6f6a61107c"),
}


def archive(cache, target):
    url, digest = ARCHIVES[target]
    path = cache / (digest + ".zip")
    if not path.exists():
        with tempfile.NamedTemporaryFile(dir=cache, delete=False) as output:
            temporary = Path(output.name)
        try:
            request = Request(url, headers={"Accept": "application/octet-stream"})
            with urlopen(request, timeout=90) as source, temporary.open("wb") as dest:
                shutil.copyfileobj(source, dest)
            if hashlib.sha256(temporary.read_bytes()).hexdigest() != digest:
                raise ValueError("Unexpected archive digest for " + url)
            os.replace(temporary, path)
        finally:
            if temporary.exists():
                temporary.unlink()
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise ValueError("Corrupt cached archive: " + str(path))
    return ZipFile(path)


def extract(zipped, destination, name):
    with zipped.open("platform-tools/" + name) as source, (destination / name).open("wb") as dest:
        shutil.copyfileobj(source, dest)


def stage_adb(cache, platform, arch, dest):
    if platform == "linux" and arch != "x64":
        raise ValueError("The Linux desktop distribution supports x64")
    exe = "adb.exe" if platform == "win32" else "adb"
    dest.mkdir()
    with archive(cache, platform) as zipped:
        extract(zipped, dest, exe)
        if platform == "win32":
            for name in ("AdbWinApi.dll", "AdbWinUsbApi.dll"):
                extract(zipped, dest, name)
        extract(zipped, dest, "NOTICE.txt")
    (dest / exe).chmod(0o755)
    version = subprocess.check_output([str(dest / exe), "version"], text=True)
    if "Version 36.0.0-13206524" not in version.splitlines():
        raise RuntimeError("Unexpected bundled ADB version: " + version)
    print(version.strip())


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--cache", type=Path, default=ROOT / "build" / "tool-downloads")
    args = parser.parse_args()
    cli = args.cli.resolve(strict=True)
    target = cli.parent / "desktop-tools"
    node = Path(shutil.which("node")).resolve()
    platform, arch, version = json.loads(subprocess.check_output(
        [str(node), "-p", "JSON.stringify([process.platform,process.arch,process.versions.node])"]))
    if version != "22.21.0":
        raise RuntimeError("Packaging requires Node 22.21.0")
    npm = shutil.which("npm.cmd" if platform == "win32" else "npm")
    project = ROOT / "apps" / "mcp"
    subprocess.run([npm, "ci", "--no-audit", "--no-fund"], cwd=project, check=True)
    subprocess.run([npm, "run", "build"], cwd=project, check=True)
    args.cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=cli.parent) as staging:
        files = Path(staging) / "desktop-tools"
        mcp = files / "mcp"
        mcp.mkdir(parents=True)
        shutil.copy2(cli, files / cli.name)
        launcher = "crossdesk-mcp" + cli.suffix
        shutil.copy2(cli, files / launcher)
        shutil.copy2(node, mcp / node.name)
        licenses = [p / "LICENSE" for p in [node.parent, node.parent.parent]]
        license_file = next((p for p in licenses if p.is_file()), None)
        if not license_file:
            raise RuntimeError("Node release LICENSE missing beside the build runtime")
        shutil.copy2(license_file, mcp / "NODE-LICENSE.txt")
        shutil.copy2(ROOT / "LICENSE", mcp / "LICENSE")
        for name in ["package-lock.json", "package.json"]:
            shutil.copy2(project / name, mcp / name)
        shutil.copytree(project / "dist", mcp / "dist")
        subprocess.run([npm, "ci", "--omit=dev", "--ignore-scripts", "--no-audit", "--no-fund"], cwd=mcp, check=True)
        # Exercise the self-contained guest with the actual platform runtime and staged paths.
        runner = mcp / "dist" / "sandbox-runner.mjs"
        request = {"command": "n=6; echo $((n*7)) > answer; cat answer; echo checked >&2; exit 7",
                   "workdir": "/work", "timeoutSec": 5}
        result = subprocess.run([str(mcp / node.name), "--permission", "--no-addons",
                                 "--no-experimental-fetch", "--wasm-max-mem-pages=1024",
                                 "--max-old-space-size=64", str(runner)],
                                input=json.dumps(request), capture_output=True, text=True,
                                timeout=8, env={"SystemRoot": os.environ["SystemRoot"]} if platform == "win32" else {})
        if result.returncode:
            raise RuntimeError(f"Bundled sandbox process exited {result.returncode}: {result.stderr[-1200:]}")
        outcome = json.loads(result.stdout)
        if (outcome["stdout"], outcome["stderr"], outcome["exitCode"]) != ("42\n", "checked\n", 7):
            raise RuntimeError("Bundled sandbox shell failed its execution check")
        stage_adb(args.cache, platform, arch, files / "platform-tools")
        subprocess.run([str(files / launcher), "--version"], check=True)
        subprocess.run([str(files / cli.name), "doctor", "--json"], check=True)
        if target.exists():
            shutil.rmtree(target)
        files.rename(target)


if __name__ == "__main__":
    main()
