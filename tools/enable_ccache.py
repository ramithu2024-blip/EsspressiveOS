"""Route PlatformIO's bare toolchain compiler names through ccache."""

import os
import shutil

Import("env")

if shutil.which("ccache"):
    wrapper_dir = os.path.join(env.subst("$BUILD_DIR"), "ccache-bin")
    os.makedirs(wrapper_dir, exist_ok=True)
    ccache = shutil.which("ccache")
    for variable in ("CC", "CXX"):
        compiler_name = os.path.basename(env.subst("$" + variable).strip())
        if compiler_name:
            wrapper = os.path.join(wrapper_dir, compiler_name)
            if os.path.lexists(wrapper):
                os.unlink(wrapper)
            os.symlink(ccache, wrapper)
    env.PrependENVPath("PATH", wrapper_dir)
    print("PlatformIO ccache wrapper enabled for " + env.get("PIOENV", "unknown"))
else:
    print("Warning: ccache is unavailable; using the normal ESP-IDF compiler")
