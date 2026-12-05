"""Hold only the private vault to model a long capture and check the Git index remains writable."""
import fcntl
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from e2e import check, write_private


def run(git, base):
    repo = base / "repo"
    state = base / "private"
    state.mkdir(mode=0o700)
    key = base / "unlock"
    write_private(key, os.urandom(32))
    env = {k:v for k,v in os.environ.items() if not k.startswith(("GIT_","XFILE_"))}
    env.update(XFILE_HOME=str(state), XFILE_UNLOCK_FILE=str(key), GIT_CONFIG_NOSYSTEM="1",
               GIT_CONFIG_GLOBAL=os.devnull, GIT_AUTHOR_NAME="Test", GIT_AUTHOR_EMAIL="test@example.invalid",
               GIT_COMMITTER_NAME="Test", GIT_COMMITTER_EMAIL="test@example.invalid")
    subprocess.run([git,"init","-q",repo],env=env, check=True)
    def cmd(*args, expected=0):
        r = subprocess.run([git,"-C",repo,*args],env=env,capture_output=True,timeout=5)
        check(r.returncode==expected, f"{args} returned {r.returncode}: {r.stderr!r}")
    (repo/"seed").write_text("first\n")
    cmd("xfile","add","--","seed")
    vault_locks = list(state.glob("trees/*/lock"))
    check(len(vault_locks)==1,"isolated vault missing")
    (repo/"private").write_text("second synthetic model\n")
    (repo/"code").write_text("independent work\n")
    with vault_locks[0].open("r+b") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        with subprocess.Popen([git,"-C",repo,"xfile","add","--","private"],env=env,
                              stdout=subprocess.DEVNULL,stderr=subprocess.PIPE) as publisher:
            try:
                rule = repo/".git"/"xfile-protected"
                for _ in range(200):
                    if "private" in rule.read_text().splitlines() and not (repo/".git/index.lock").exists():
                        break
                    time.sleep(.01)
                else:
                    raise AssertionError("publisher did not release the Git index while capture was pending")
                cmd("add","code")
                cmd("commit","-qm","independent source")
                cmd("xfile--service","protect","release","--","private",expected=3)
                attempt=subprocess.run([git,"-C",repo,"add","-f","--","private"],env=env,capture_output=True)
                check(attempt.returncode!=0,"in-flight protected model was force-staged")
            finally:
                fcntl.flock(lock, fcntl.LOCK_UN)
            _, error = publisher.communicate(timeout=10)
            check(publisher.returncode==0,error)
    cmd("check-ignore","-q","--","private")
    print("PASS concurrent normal code commit during publication; explicit protection release and forced staging both refused")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        run(str(Path(sys.argv[1]).resolve()), Path(tmp).resolve())
