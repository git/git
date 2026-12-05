"""The same checkout name must not authorize an earlier repository's shares."""
from pathlib import Path
import json
import os
import subprocess
import sys
import tempfile
from e2e import write_private


def check(git, base):
    state=base/'state'; state.mkdir(mode=0o700)
    key=base/'key'; write_private(key,os.urandom(32))
    repo=base/'work'
    env={k:v for k,v in os.environ.items() if not k.startswith(('GIT_','XFILE_'))}
    env.update(HOME=str(base), XFILE_HOME=str(state), XFILE_UNLOCK_FILE=str(key),
               GIT_CONFIG_NOSYSTEM='1',GIT_CONFIG_GLOBAL='/dev/null')
    def run(*args,rc=0):
        r=subprocess.run([git,*map(str,args)],capture_output=True,text=True,env=env)
        assert r.returncode==rc,(args,r.returncode,r.stderr)
        return r.stdout.strip()
    run('init','-q',repo)
    run('-C',repo,'remote','add','origin','https://example.invalid/first')
    pub=run('-C',repo,'xfile--service','identity','init')
    for name in ('first','second'):
        profile=base/name
        write_private(profile,('workspace '+os.urandom(16).hex()+'\nname owner\nroot '+str(repo)+
                      '\nlisten tcp:127.0.0.1:6100\npeer recipient '+pub+' tcp:127.0.0.1:6101\n').encode())
    run('-C',repo,'xfile--service','config','import','--file',base/'first')
    (repo/'model').write_text('working data')
    run('-C',repo,'xfile','add','--to=recipient','--','model')
    run('-C',repo,'xfile--service','config','import','--file',base/'second')
    run('-C',repo,'xfile','add','--','model',rc=4)
    run('-C',repo,'xfile--service','run','--role=peer',rc=4)
    run('-C',repo,'xfile--service','config','import','--file',base/'first')
    run('-C',repo,'remote','set-url','origin','https://example.invalid/other')
    run('-C',repo,'xfile','add','--','model',rc=4)
    repo.rename(base/'former')
    run('init','-q',repo)
    assert json.loads(run('-C',repo,'xfile','list','--json'))==[]
    (repo/'fresh').write_text('other repo')
    run('-C',repo,'xfile','add','--','fresh')
    assert [entry['path'] for entry in json.loads(run('-C',repo,'xfile','list','--json'))]==['fresh']
    print('PASS retained data bound to local checkout instance, workspace ID and original remote URL')


if __name__=='__main__':
    with tempfile.TemporaryDirectory() as d:
        check(str(Path(sys.argv[1]).resolve()),Path(d).resolve())
