#!/usr/bin/env python3
"""Run native audio tests with private PipeWire, policy-only WirePlumber and D-Bus.

No real audio devices, user configuration, or session services are used.
"""
import os
import pathlib
import subprocess
import sys
import tempfile
import time
import socket
import select
import signal

def main():
    with tempfile.TemporaryDirectory(prefix="spotify-radio-test-") as folder:
        root = pathlib.Path(folder)
        for name in ("runtime", "config", "state", "data", "cache"):
            (root / name).mkdir(mode=0o700)
        env = dict(os.environ)
        for key, name in (("XDG_RUNTIME_DIR", "runtime"), ("XDG_CONFIG_HOME", "config"),
                          ("XDG_STATE_HOME", "state"), ("XDG_DATA_HOME", "data"), ("XDG_CACHE_HOME", "cache")):
            env[key] = str(root / name)
        env["PIPEWIRE_RUNTIME_DIR"] = env["XDG_RUNTIME_DIR"]
        env["PIPEWIRE_REMOTE"] = "pipewire-0"
        # Prevent an inherited user override from pointing at the live server.
        for key in ("PIPEWIRE_CONFIG_DIR", "PIPEWIRE_CONFIG_NAME", "WIREPLUMBER_CONFIG_DIR", "PIPEWIRE_PROPS"):
            env.pop(key, None)
        env["SR_TEST_ROOT"] = str(root)
        env["GIO_USE_VFS"] = "local"
        env["GSETTINGS_BACKEND"] = "memory"
        # No standard service directories: no GVFS or portal activation.
        bus_config = root / "session.conf"
        bus_config.write_text('''<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=''' + str(root / "runtime") + '''</listen>
  <policy context="default">
    <allow own="*"/><allow send_destination="*"/><allow receive_sender="*"/>
  </policy>
</busconfig>''')
        # dbus-run-session supplies the private bus to every child below.
        return subprocess.call(["dbus-run-session", "--config-file=" + str(bus_config), "--", sys.executable, __file__, "--child", *sys.argv[1:]], env=env)

def child():
    root = pathlib.Path(os.environ["SR_TEST_ROOT"])
    processes = []
    logs = []
    test = None
    parent, control = socket.socketpair()
    def stop_services():
        for process in reversed(processes):
            if process.poll() is None:
                process.terminate()
        for process in reversed(processes):
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill(); process.wait()
        processes.clear()
    def start_services():
        for command in (["pipewire"], ["wireplumber", "--profile=policy"]):
            log = open(root / (command[0] + ".log"), "a+")
            logs.append(log)
            processes.append(subprocess.Popen(command, stdout=log, stderr=log))
            deadline = time.monotonic() + 5
            while command[0] == "pipewire" and not (root / "runtime/pipewire-0").exists():
                if processes[-1].poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError("Private PipeWire failed to start")
                time.sleep(.02)
    try:
        start_services()
        env = dict(os.environ, SR_TEST_CONTROL_FD=str(control.fileno()))
        test = subprocess.Popen([sys.argv[2]], env=env, pass_fds=(control.fileno(),), start_new_session=True)
        control.close()
        deadline = time.monotonic() + 75
        while test.poll() is None:
            if time.monotonic() > deadline:
                raise RuntimeError("Audio test timed out")
            if select.select([parent], [], [], .1)[0]:
                command = parent.recv(128)
                if command == b"restart\n":
                    stop_services(); start_services()
                    parent.sendall(b"ready\n")
                elif command:
                    raise RuntimeError("Unknown test control command")
                else:
                    test.wait(timeout=5)
        if test.returncode:
            raise RuntimeError(f"Audio test exited {test.returncode}")
        return 0
    except Exception as error:
        print(error, file=sys.stderr)
        for log in logs:
            log.flush(); log.seek(0); print(log.read()[-12000:], file=sys.stderr)
        return 1
    finally:
        parent.close(); control.close()
        if test is not None:
            # Reap the test and any crash-test child even after an assertion failure.
            try:
                os.killpg(test.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            test.wait()
        stop_services()
        for log in logs:
            log.close()

if __name__ == "__main__":
    sys.exit(child() if len(sys.argv)>1 and sys.argv[1]=="--child" else main())
