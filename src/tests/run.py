import argparse
import json
from pathlib import Path
import re
import signal
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
WD = str(ROOT / "watchdog")
WORKER = str(ROOT / "demo" / "worker")
UNIT = str(ROOT / "tests" / "unit")


def command(path, *args):
    return [WD, "--state-dir", str(path), "--", *map(str, args)]


def run(args, expected=0, data=None):
    result = subprocess.run(args, input=data, capture_output=True, timeout=20)
    assert result.returncode == expected, (args, result.returncode, result.stderr)
    return result


def text(path):
    return path.read_text() if path.exists() else ""


def logs(path):
    return text(path / "watchdog.log")


def output(path):
    return text(path / "child.log")


def wait_for(path, token, child):
    limit = time.monotonic() + 8
    while time.monotonic() < limit:
        if token in text(path):
            return
        assert child.poll() is None, child.returncode
        time.sleep(0.02)
    raise AssertionError(f"missing {token!r} in {path.name}")


def test01(d):
    run(command(d, WORKER, "steady"), data=b"input to watchdog only\n")
    feed = output(d)
    assert "stdin EOF" in feed and "worker stderr: ready" in feed
    assert "worker stdout: complete" in feed
    log = logs(d)
    assert log.count("child_start") == 1 and "cpu_pct=N/A" in log
    assert re.search(r"cpu_pct=[0-9.]+ rss_mib=[0-9.]+", log)
    assert "cause=exit code=0" in log
    return "실행 1회, 표준 입력 EOF, stdout·stderr 저장, CPU N/A 및 수치 표본 확인, 종료 0."


def test02(d):
    run(command(d, WORKER, "fail-once", d / "once.marker"))
    log = logs(d)
    assert log.count("child_start") == 2 and log.count("restart_scheduled") == 1
    assert log.index("cause=exit code=7") < log.index("cause=exit code=0")
    return "첫 종료 7, 재시작 1회, 두 번째 자식과 Watchdog 종료 0."


def test03(d):
    run(command(d, WORKER, "crash", 7), 3)
    log = logs(d)
    assert log.count("child_start") == 3 and log.count("restart_scheduled") == 2
    report = text(d / "crash-report.txt")
    assert "window_s=60 threshold=3 failures=3" in report
    lines = re.findall(r"^time=\S+ pid=(\d+) cause=exit code=7$", report, re.M)
    assert len(set(lines)) == 3 and "restart_blocked" in log
    return "실행 3회, 재시작 2회, 종료 3. 리포트에 시각·PID·원인·코드 7이 3건 기록됨."


def test04(d):
    run(command(d, WORKER, "mem-once", d / "once.marker"))
    log = logs(d)
    peak = max(map(float, re.findall(r"rss_mib=([\d.]+)", log)))
    assert peak > 128 and log.count("failure ") == 1
    assert re.search(r"failure .*cause=RSS_LIMIT", log)
    assert log.count("restart_scheduled") == 1 and "192 MiB resident" in output(d)
    return f"최고 RSS {peak:.2f} MiB. RSS_LIMIT 1건, 재시작 1회, 최종 종료 0."


def test05(d):
    args = command(d, WORKER, "stubborn")
    with subprocess.Popen(args) as first:
        try:
            wait_for(d / "child.log", "stubborn: ready", first)
            result = run(command(d, WORKER, "steady"), 2)
            assert b"already in use" in result.stderr
            assert logs(d).count("child_start") == 1
            different = d.parent / "independent"
            run(command(different, "/bin/true"))
            assert "child_start" in logs(different) and first.poll() is None
        finally:
            if first.poll() is None:
                first.terminate()
                assert first.wait(timeout=8) == 143
    run(command(d, WORKER, "steady"))
    return "동일 경로 요청 종료 2. 별도 경로는 동시 실행 후 종료 0. 잠금 해제 뒤 같은 경로 재사용 성공."


def test06(d):
    for args in ([WD, "--bogus"], [WD, "--state-dir", str(d), "--"]):
        result = run(args, 2)
        assert b"usage:" in result.stderr and not d.exists()
    return "잘못된 옵션과 명령 누락 모두 사용법 표시, 종료 2. 상태 디렉터리 생성 없음."


def test07(d):
    a, b = d.with_suffix(".a"), d.with_suffix(".b")
    result = run(command(a, a / "does-not-exist"), 4)
    assert b"execvp" in result.stderr and b"errno=2" in result.stderr
    assert "reaped" in logs(a) and "restart_scheduled" not in logs(a)
    run(command(b, WORKER, "crash", 127), 3)
    assert "exec_error" not in logs(b) and logs(b).count("restart_scheduled") == 2
    assert text(b / "crash-report.txt").count("cause=exit code=127") == 3
    return "ENOENT 종료 4, 재시작 0회. 실행 후 127은 장애 3건, 재시작 2회, 종료 3."


def test08(d):
    with subprocess.Popen(command(d, WORKER, "stubborn")) as proc:
        try:
            wait_for(d / "child.log", "stubborn: ready", proc)
            match = re.search(r"child_start attempt=1 pid=(\d+)", logs(d))
            assert match is not None
            child_pid = match[1]
        finally:
            if proc.poll() is None:
                proc.terminate()
                assert proc.wait(timeout=8) == 143
    before_events, before_child = logs(d), output(d)
    assert "signal=SIGTERM cause=user" in before_events
    assert "signal=SIGKILL" in before_events and "watchdog_exit code=143" in before_events
    assert not Path(f"/proc/{child_pid}").exists() and "restart_scheduled" not in before_events
    run(command(d, WORKER, "steady"))
    assert logs(d).startswith(before_events) and output(d).startswith(before_child)
    assert "worker stdout: complete" in output(d)[len(before_child):]
    return "SIGTERM 후 SIGKILL, 자식 회수 확인, 종료 143. 재실행 후 이전 두 로그 보존 및 새 기록 추가."


def test09(d):
    total, mib = 3670016, 1048576
    run(command(d, WORKER, "spam", total))
    files = [(d / name).read_bytes() for name in ("child.log.2", "child.log.1", "child.log")]
    assert list(map(len, files)) == [mib, mib, mib // 2]
    kept = b"".join(files)
    expected = bytes(i % 251 for i in range(total - len(kept), total))
    assert kept == expected
    return "3.5 MiB 출력 후 1·1·0.5 MiB 파일 3개. 보존된 마지막 2.5 MiB를 바이트 단위로 비교해 일치."


def test10(d):
    run([UNIT, "boundaries"])
    return "60초 경계 BLOCK, 61초 RESTART. 128 MiB는 감시 유지, 1바이트 초과는 종료 요청."


def test11(d):
    run(command(d, WORKER, "raise-term"), 3)
    report = text(d / "crash-report.txt")
    assert report.count("cause=signal code=15") == 3
    return "자체 SIGTERM을 사용자 종료와 구분. 리포트에 signal 15 세 건, 종료 3."


def test12(d):
    d.mkdir()
    run([UNIT, str(d)])
    assert list(d.iterdir()) == [d / "crash-report.txt"]
    assert text(d / "crash-report.txt") == "previous"
    alternate = d / "integration"
    alternate.mkdir()
    (alternate / "crash-report.txt").mkdir()
    run(command(alternate, WORKER, "crash", 7), 4)
    assert not list(alternate.glob(".crash-report.*.tmp"))
    run(command(alternate, "/bin/true"))
    return "부분 쓰기와 EINTR 후 5바이트 일치. 교체 실패 시 기존 보고서 보존·임시 파일 정리. 통합 종료 4 후 잠금 재사용."


def test13(d):
    with subprocess.Popen(command(d, WORKER, "crash", 7)) as proc:
        try:
            wait_for(d / "watchdog.log", "restart_scheduled", proc)
        finally:
            if proc.poll() is None:
                proc.send_signal(signal.SIGINT)
                assert proc.wait(timeout=5) == 130
    assert logs(d).count("child_start") == 1 and "watchdog_exit code=130" in logs(d)
    return "첫 재시작 대기 중 SIGINT 전달. 실행 1회, 재시작 0회, 종료 130."


def test14(d):
    result = run([str(ROOT / "tests" / "wakeup"), *command(d, WORKER, "quiet")[1:]], 143)
    assert b"self-pipe ready before poll" in result.stderr
    log = logs(d)
    assert "signal=SIGTERM cause=user" in log
    assert "reaped" in log and "restart_scheduled" not in log
    return "자식의 두 파이프가 닫힌 뒤 poll 직전에 SIGTERM 주입. self-pipe 읽기 가능 확인, 회수 후 종료 143."


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--json", type=Path, help="save measured test results")
    args = parser.parse_args()
    tests = [test01, test02, test03, test04, test05, test06, test07,
             test08, test09, test10, test11, test12, test13, test14]
    results = []
    with tempfile.TemporaryDirectory(prefix="watchdog-tests-") as directory:
        for number, test in enumerate(tests, 1):
            test_id = f"TEST-{number:02}"
            try:
                actual, status = test(Path(directory) / f"case-{number:02}"), "통과"
            except (AssertionError, OSError, subprocess.TimeoutExpired) as error:
                actual, status = repr(error), "실패"
            results.append({"id": test_id, "actual": actual, "status": status})
            print(f"{test_id} {status}: {actual}", flush=True)
    if args.json:
        args.json.write_text(json.dumps(results, ensure_ascii=False, indent=2), encoding="utf-8")
    return int(any(item["status"] != "통과" for item in results))


if __name__ == "__main__":
    raise SystemExit(main())
