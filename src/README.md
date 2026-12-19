# Process Watchdog

시스템프로그래밍 텀프로젝트 · 이현성 (2019136109)

Linux에서 비대화형 프로그램 하나를 감시한다. 비정상 종료나 RSS 초과 시 다시 실행하고, 60초 이내 장애가 3건이면 재시작을 멈춘다.

## 빌드와 테스트

Linux, C17 컴파일러, GNU make가 필요하다. 테스트에는 Python 3과 메모리 테스트용 여유 메모리 약 192 MiB가 필요하다.

~~~bash
make
make test
~~~

## 정상 실행

~~~bash
run=$(mktemp -d)
./watchdog --state-dir "$run/normal" -- ./demo/worker steady
printf 'watchdog exit=%s\n' "$?"
cat "$run/normal/watchdog.log"
cat "$run/normal/child.log"
~~~

- `watchdog.log`: 자원 샘플, 자식의 종료 사유, 재시작 결정
- `child.log`: 자식의 표준 출력과 표준 오류
- `crash-report.txt`: 재시작 차단 시점의 장애 시각, PID, 원인, 코드

| Watchdog 종료 코드 | 의미 |
|---|---|
| 0 | 대상 정상 완료 |
| 2 | 잘못된 사용법 또는 같은 상태 디렉터리를 이미 사용 중 |
| 3 | 반복 장애 차단 및 리포트 저장 |
| 4 | 실행 준비, 감시, 파일 처리 또는 정리 오류 |
| 130 / 143 | 사용자 SIGINT / SIGTERM을 처리하고 종료 |

## 예외 상황 시연

위와 같은 셸에서 이어서 실행한다. 처음부터 다시 시연할 때는 `run=$(mktemp -d)`로 새 경로를 만든다.

### 일시 장애와 반복 장애

~~~bash
./watchdog --state-dir "$run/recover" -- ./demo/worker fail-once "$run/recover/once.marker"
printf 'recovery exit=%s\n' "$?"
grep -E 'child_start|reaped|restart_scheduled|watchdog_exit' "$run/recover/watchdog.log"

./watchdog --state-dir "$run/loop" -- ./demo/worker crash 7
printf 'crash-loop exit=%s\n' "$?"
cat "$run/loop/crash-report.txt"
~~~

`fail-once`는 재시작 1회와 종료 0, `crash 7`은 재시작 2회와 종료 3을 확인한다.

### 잘못된 옵션

~~~bash
./watchdog --bogus
printf 'invalid-input exit=%s\n' "$?"
~~~

### 중복 요청과 종료

~~~bash
./watchdog --state-dir "$run/shared" -- ./demo/worker stubborn &
watchdog_pid=$!
until grep -q 'stubborn: ready' "$run/shared/child.log" 2>/dev/null; do
    kill -0 "$watchdog_pid" 2>/dev/null || break
    sleep 0.1
done

child_pid=$(awk '/child_start/ {sub(/^pid=/, "", $NF); print $NF; exit}' "$run/shared/watchdog.log")
ps -o pid,ppid,stat,rss -p "$child_pid"
./watchdog --state-dir "$run/shared" -- ./demo/worker steady
printf 'duplicate exit=%s\n' "$?"
kill -TERM "$watchdog_pid"
wait "$watchdog_pid"
printf 'requested-stop exit=%s\n' "$?"
grep -E 'stop_sent|reaped|watchdog_exit' "$run/shared/watchdog.log"
ps -o pid,ppid,stat,rss -p "$child_pid" || printf 'child reaped\n'

./watchdog --state-dir "$run/shared" -- ./demo/worker steady
cat "$run/shared/child.log"
~~~

중복 요청의 종료 코드 2, 첫 Watchdog의 종료 코드 143, 자식 회수 전후의 `ps` 출력을 확인한다. 재실행하면 `child.log`에 이전 메시지와 새 출력이 함께 남는다.

### 메모리 초과

~~~bash
./watchdog --state-dir "$run/memory" -- ./demo/worker mem-once "$run/memory/once.marker"
grep -E 'rss_mib|RSS_LIMIT|watchdog_exit' "$run/memory/watchdog.log"
~~~

첫 자식의 RSS가 128 MiB를 넘으면 `RSS_LIMIT`이 기록된다. 재시작한 자식은 정상 종료한다.

## 주요 소스

| 파일 | 담당 |
|---|---|
| `main.c` | 상태 디렉터리 잠금과 감시 루프 |
| `process.c` | 자식 실행, 파이프 연결, 자식 회수 |
| `monitor.c` | `/proc/<pid>/stat`에서 CPU 사용률과 RSS 계산 |
| `policy.c` | 60초 장애 집계와 재시작 결정 |
| `log.c` | 순환 로그와 차단 리포트 |

## 감시 루프

`poll()`은 출력 파이프, 실행 상태 파이프, 시그널 알림 파이프를 감시한다. `SIGCHLD`·`SIGINT`·`SIGTERM` 핸들러는 알림 파이프에 한 바이트를 써서 루프를 깨운다. 자식의 종료 상태는 `waitpid()`로 확인한다.

타임아웃은 다음 자원 샘플, 강제 종료 또는 재시작까지 남은 시간이다. `make test`의 TEST-14는 두 자식 파이프가 닫힌 뒤 `poll()` 직전에 `SIGTERM`을 넣어 알림 파이프가 준비되는지 확인한다.
