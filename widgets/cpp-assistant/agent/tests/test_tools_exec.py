import tools_exec


def test_exec_python_stdout():
    res = tools_exec.exec_python("print(2 + 2)")
    assert res["ok"] is True
    assert "4" in res["stdout"]


def test_exec_bash_stdout():
    res = tools_exec.exec_bash("printf hi")
    assert res["ok"] is True
    assert res["stdout"] == "hi"


def test_exec_bash_timeout():
    res = tools_exec.exec_bash("sleep 5", timeout=1)
    assert res["ok"] is False
    assert "timed out" in res["error"].lower()


def test_exec_python_error_captured():
    res = tools_exec.exec_python("raise ValueError('boom')")
    assert res["ok"] is False
    assert "ValueError" in res["stderr"]
