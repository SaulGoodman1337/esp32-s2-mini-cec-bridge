# PlatformIO pre-Skript: FW_VERSION aus der Umgebung (CI: Tag-Name) oder aus
# "git describe", sonst "dev".
import os
import subprocess

Import("env")  # noqa: F821

v = os.environ.get("FW_VERSION", "").strip()
if not v:
    try:
        v = subprocess.check_output(
            ["git", "describe", "--tags", "--always", "--dirty"],
            cwd=env.subst("$PROJECT_DIR"), stderr=subprocess.DEVNULL).decode().strip()
    except Exception:
        v = ""
v = v or "dev"
print("FW_VERSION=%s" % v)
env.Append(CPPDEFINES=[("FW_VERSION", env.StringifyMacro(v))])
