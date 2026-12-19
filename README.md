# Process Watchdog

Linux에서 프로그램을 실행해 CPU와 메모리 사용량을 기록하는 C 도구다. 대상이 비정상 종료하거나 RSS가 128 MiB를 넘으면 다시 실행한다. 최근 60초 안에 장애가 세 건이면 더 이상 재시작하지 않고 `crash-report.txt`에 시각, PID, 원인과 종료 코드를 남긴다.

## 실행 환경

- Linux 또는 WSL 2의 Ubuntu. Ubuntu 22.04.5 LTS에서 검증했다.
- C17 컴파일러와 GNU Make. GCC 11.4.0을 사용했다.
- 자동 테스트에는 Python 3과 메모리 초과 테스트를 위한 여유 메모리가 필요하다.

## 빌드 및 실행

~~~bash
git clone https://github.com/hyunseong0307/process-watchdog.git
cd process-watchdog/src
make
make test
~~~

아래 시연 명령은 `src/`에서 같은 Bash 터미널로 순서대로 실행한다. 시연을 처음부터 반복하려면 `run=$(mktemp -d)`부터 실행한다.

### 정상 실행과 결과 확인

~~~bash
run=$(mktemp -d)
./watchdog --state-dir "$run/normal" -- ./demo/worker steady
printf 'watchdog exit=%s\n' "$?"
grep -m 2 ' sample ' "$run/normal/watchdog.log"
cat "$run/normal/child.log"
~~~

종료 코드는 `0`이다. 감시 기록의 `cpu_pct`와 `rss_mib`, 자식 로그의 `complete`를 확인한다. 첫 CPU 표본은 `N/A`로 기록된다.

### 같은 상태 디렉터리로 동시 실행

~~~bash
./watchdog --state-dir "$run/shared" -- ./demo/worker stubborn &
wd=$!
until grep -q 'stubborn: ready' "$run/shared/child.log" 2>/dev/null; do
    kill -0 "$wd" 2>/dev/null || break
    sleep 0.1
done
./watchdog --state-dir "$run/shared" -- ./demo/worker steady
printf 'duplicate exit=%s\n' "$?"
~~~

첫 실행이 디렉터리를 잠근 상태에서 두 번째 요청은 오류를 표시하고 `2`로 종료한다. 첫 실행은 다음 종료 시연에서 사용한다.

### 잘못된 입력

~~~bash
./watchdog --bogus
printf 'invalid exit=%s\n' "$?"
~~~

사용법이 출력되고 종료 코드는 `2`다.

### 실행 중 종료와 로그 보존

~~~bash
kill -TERM "$wd"
wait "$wd"
printf 'stop exit=%s\n' "$?"
grep -E 'stop_sent|reaped|watchdog_exit' "$run/shared/watchdog.log"
./watchdog --state-dir "$run/shared" -- ./demo/worker steady
cat "$run/shared/child.log"
~~~

`SIGTERM`을 무시하는 시연용 대상은 3초 뒤 `SIGKILL`로 종료된다. `reaped`는 자식 회수를 나타내고 Watchdog의 종료 코드는 `143`이다. 같은 경로로 재실행하면 이전 `stubborn: ready`와 새 `complete`를 모두 확인할 수 있다.

### 반복 장애 차단

~~~bash
./watchdog --state-dir "$run/crash" -- ./demo/worker crash 7
printf 'watchdog exit=%s\n' "$?"
cat "$run/crash/crash-report.txt"
~~~

자식의 코드 `7`이 세 건 기록된다. 첫 두 장애 뒤에 재시작하고, 세 번째 장애에서 차단하며 Watchdog은 `3`을 반환한다.

## 시연과 문서

[시연 동영상 보기](https://drive.google.com/file/d/14Vmvm4OqQKlXJzCNLPjFseo51kS4ka6H/view?usp=sharing)

- [사용자 시나리오](docs/이현성_user-scenario.md)
- [요구사항·기능·함수·테스트 명세](docs/이현성_spec.xlsx)
- [최종 보고서 PDF](docs/이현성_report.pdf)와 [LaTeX 원본](docs/이현성_report.tex)
- [발표 자료 PDF](slides/이현성_Process_Watchdog_5분발표.pdf)와 [PPTX 원본](slides/이현성_Process_Watchdog_5분발표.pptx)

보고서를 다시 만들려면 한글 패키지 `kotex`와 TikZ가 포함된 TeX Live를 사용한다. 저장소 최상위에서 아래 명령을 실행한다. 보고서 그림은 `docs/figures/`에 있다.

~~~bash
cd docs
xelatex -halt-on-error 이현성_report.tex
xelatex -halt-on-error 이현성_report.tex
~~~
