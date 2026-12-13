"""Select a named entry using the Files page's actual byte sorting and paging."""
import json
import shlex


def select_entry(shell, tap, directory, name):
    code = ("import os,json; p=" + repr(directory) +
            "; e=list(os.scandir(p)); assert len(e)<=1024; "
            "print(json.dumps([x.name for x in sorted(e,key=lambda x:(not x.is_dir(follow_symlinks=False),os.fsencode(x.name).lower()))]))")
    entries = json.loads(shell("python3 -c " + shlex.quote(code)))
    index = entries.index(name)
    for _ in range(index // 15):
        tap(600, 1500)
    tap(280, 245 + (index % 15) * 76 + 35)
