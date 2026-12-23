"""Where the built programs are. A missing one fails the test that needs it, with the command that builds it;
`pytest --skip-unbuilt` skips those tests instead (see conftest.py)."""
import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ENGINE_BUILD = os.path.join(ROOT, "cpp", "build")
PLUGIN_BUILD = os.path.join(ROOT, "plugin", "build")


class NotBuilt(Exception):
    pass


def _fail(message):
    raise NotBuilt(message)


on_missing = _fail


def _existing(path, how_to_build):
    for candidate in (path, path + ".exe"):
        if os.path.exists(candidate):
            return candidate
    return on_missing(f"{os.path.relpath(path, ROOT)} is not built: {how_to_build}")


def engine_tool(name):
    """A command-line tool of the engine, such as "osl_render"."""
    return _existing(os.path.join(ENGINE_BUILD, name), "cmake -S cpp -B cpp/build && cmake --build cpp/build")


def plugin_tool(name):
    """A program from the plugin build, such as "osl_shootout"."""
    return _plugin_artefact(name, name)


def plugin_vst3():
    return _plugin_artefact("OsLimiter", "VST3", "os-limiter.vst3")


def _plugin_artefact(target, *path):
    return _existing(os.path.join(PLUGIN_BUILD, f"{target}_artefacts", "Release", *path),
                     "cmake -S plugin -B plugin/build -DCMAKE_BUILD_TYPE=Release && cmake --build plugin/build")
