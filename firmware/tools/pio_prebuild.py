# PlatformIO pre-build hook: keep src/webapp.h in step with web/app.html.
Import("env")  # noqa: F821
import os
import subprocess
import sys

subprocess.check_call([sys.executable, os.path.join(env["PROJECT_DIR"], "tools", "make_avatars.py")])  # noqa: F821
subprocess.check_call([sys.executable, os.path.join(env["PROJECT_DIR"], "tools", "make_web.py")])  # noqa: F821
subprocess.check_call([sys.executable, os.path.join(env["PROJECT_DIR"], "tools", "make_bootlogo.py")])  # noqa: F821
