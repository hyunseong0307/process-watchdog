# 사용자 시나리오 — Process Watchdog

| 항목 | 내용 |
|---|---|
| 과목 | 시스템프로그래밍 |
| 팀명 | 이현성 |
| 팀원 (이름/학번) | 이현성 / 2019136109 |
| 프로젝트 주제 | 크래시 루프 방지 정책을 갖춘 프로세스 자원 감시 및 자동 복구 도구 |
| 문서 버전 | v3 |
| 수정일 | 2026-12-10 |

## 1. 프로젝트 개요

Process Watchdog은 Linux에서 대상 프로그램을 직접 실행하고 감시하는 C 명령행 도구다. 실행 중에는 1초마다 CPU 사용률과 메모리 사용량(RSS)을 기록한다. 대상이 비정상 종료하거나 RSS가 128 MiB를 넘으면 종료를 확인한 뒤 재시작한다. 최근 60초 이내에 장애가 세 건이면 재시작을 멈추고 리포트를 남긴다.

## 2. 사용자

| 사용자 | 목적 |
|---|---|
| Linux 운영자 | 비대화형 프로그램을 감시하고 일시 장애에서 복구한다. 반복 장애가 발생하면 리포트로 종료 원인을 확인한다. |

## 3. 사용자 시나리오

### SC-01 정상 감시 및 작업 완료

운영자가 정상적으로 처리되는 작업의 실행 결과와 자원 사용량을 확인한다.

~~~bash
./watchdog --state-dir ./run-normal -- ./demo/worker steady
~~~

1. Watchdog이 상태 디렉터리를 잠그고 작업을 시작한다.
2. 운영자는 `watchdog.log`에서 PID, CPU 사용률, RSS를 확인하고 `child.log`에서 작업 출력을 읽는다.
3. 작업이 끝나면 Watchdog이 자식을 회수하고 종료 코드 `0`을 반환한다. `child.log`에 `complete`가 남는다.

관련 요구사항 `REQ-01, REQ-02, REQ-03, REQ-06, REQ-07`

### SC-02 예외 상황 · 일시 장애 후 복구

운영자가 일시적인 장애 이후 같은 작업이 다시 실행되는지 확인한다. 이전 실행의 마커 파일이 없는 경로에서 시작한다.

~~~bash
./watchdog --state-dir ./run-recover -- ./demo/worker fail-once ./run-recover/once.marker
~~~

1. 첫 자식은 마커를 만들고 코드 `7`로 종료한다.
2. Watchdog은 장애를 기록하고 1초 뒤 새 자식을 실행한다. 새 자식은 마커를 확인하고 정상 종료한다.
3. 운영자는 `watchdog.log`에서 재시작 1회와 최종 종료 코드 `0`을 확인한다.

RSS가 128 MiB를 초과한 경우에도 자식을 종료·회수한 뒤 재시작한다. 이때 장애 원인은 `RSS_LIMIT`으로 기록한다.

관련 요구사항 `REQ-01, REQ-03, REQ-04, REQ-05, REQ-06`

### SC-03 예외 상황 · 크래시 루프 차단

운영자가 반복 장애가 발생했을 때 재시작이 차단되는지 확인한다. 새 상태 디렉터리에서 시작한다.

~~~bash
./watchdog --state-dir ./run-loop -- ./demo/worker crash 7
~~~

1. 첫 두 자식은 각각 코드 `7`로 종료한다. Watchdog은 장애를 기록하고 매번 1초 뒤 재시작한다.
2. 최근 60초 안에 세 번째 장애가 들어오면 Watchdog이 추가 실행을 멈추고 `crash-report.txt`를 저장한다.
3. 운영자는 Watchdog 종료 코드 `3`과 리포트의 장애 3건을 확인한다. 각 건에는 시각, 자식 PID, 종료 원인과 코드가 남는다.

관련 요구사항 `REQ-01, REQ-03, REQ-04, REQ-06, REQ-08`

### SC-04 예외 상황 · 중복 요청과 실행 중 종료

운영자가 같은 경로로 동시 실행을 요청한 뒤, 첫 실행을 안전하게 종료하고 로그를 확인한다.

~~~bash
./watchdog --state-dir ./run-shared -- ./demo/worker stubborn &
wd=$!
grep -m 1 'stubborn: ready' ./run-shared/child.log
~~~

1. `stubborn: ready`를 확인한 뒤 같은 경로로 `steady` 모드를 실행한다. 두 번째 요청은 잠금에 걸려 코드 `2`로 종료한다.
2. 첫 Watchdog에 `kill -TERM "$wd"`를 보낸다. 자식이 종료 요청을 무시하므로 Watchdog은 3초 뒤 `SIGKILL`을 보내고 자식을 회수한다. Watchdog은 코드 `143`으로 종료한다.
3. 같은 경로에서 `steady`를 다시 실행한다. 이전 `stubborn: ready`와 새 `complete`가 `child.log`에 함께 남고 잠금을 다시 획득할 수 있다.

관련 요구사항 `REQ-03, REQ-06, REQ-07, REQ-08`

## 4. 시스템 구조

### 4.1 프로세스 구성

~~~text
운영자 ── 실행 명령 / 종료 요청 ──> Watchdog
                                    │  fork + execvp
                                    ▼
                               대상 프로그램
                                    │  stdout / stderr
                                    └── 출력 파이프 ──> Watchdog ──> child.log
~~~

Watchdog은 직접 실행한 자식 하나의 사용량을 `/proc/<pid>/stat`에서 읽고, 종료 상태를 `waitpid`로 회수한다. 자식의 표준 입력은 `/dev/null`에 연결한다. 감시가 끝나면 로그, 파이프, 잠금 파일 디스크립터를 닫는다.

### 4.2 IPC와 동기화

| 위치 | 방식 | 사용 이유 |
|---|---|---|
| 자식 출력 | 출력 파이프 | 표준 출력과 표준 오류를 받아 저장한다. |
| 자식 실행 준비 | 실행 상태 파이프 | `execvp` 자체가 실패한 경우와 실행된 대상이 코드 `127`을 반환한 경우를 구분한다. |
| Watchdog 알림 | 시그널 알림 파이프와 `poll` | 종료 시그널이 대기 직전에 도착해도 감시 루프가 반응한다. |
| 상태 디렉터리 | `flock` | 동일 경로를 두 Watchdog이 동시에 쓰는 것을 막는다. |

### 4.3 데이터 저장 형식

| 파일 | 형식과 기록 내용 |
|---|---|
| `watchdog.log` | 텍스트. 시각, 이벤트 이름, PID와 자원 샘플, 종료·재시작 기록 |
| `child.log` | 바이트 스트림. 자식의 표준 출력과 표준 오류 |
| `crash-report.txt` | 텍스트. 차단 기준과 최근 장애별 시각, PID, 종료 원인과 코드 |

두 로그는 1 MiB 단위로 순환하며 이전 파일 두 개까지 유지한다. 차단 리포트는 임시 파일에 기록한 뒤 교체한다.

## 5. 역할 분담

| 팀원 | 담당 |
|---|---|
| 이현성 (1인) | 요구사항과 구조 설계, C 구현, 테스트, 문서 및 최종 시연 |

## 6. UML

### 유스케이스

~~~plantuml
@startuml
left to right direction
actor "운영자" as User
rectangle "Process Watchdog" {
  usecase "대상 프로그램 실행·감시" as Watch
  usecase "로그·리포트 확인" as Review
  usecase "감시 종료 요청" as Stop
  usecase "일시 장애 복구" as Recover
  usecase "반복 장애 차단" as Block
}
User -- Watch
User -- Review
User -- Stop
Recover ..> Watch : <<extend>>\n[최근 60초 장애 1~2건]
Block ..> Watch : <<extend>>\n[최근 60초 장애 3건]
@enduml
~~~

### 시퀀스 · 반복 장애 차단 (SC-03)

~~~plantuml
@startuml
actor "운영자" as User
participant "Watchdog" as Watch
participant "대상 프로그램" as Worker
database "로그·리포트" as Logs
User -> Watch : crash 모드 실행
Watch -> Watch : 상태 디렉터리 잠금
loop 최초 실행과 재시작 두 번
  Watch -> Worker : fork / execvp
  Worker --> Watch : 종료 코드 7 (waitpid)
  Watch -> Logs : 장애 원인 기록
  alt 최근 60초 장애가 1~2건
    Watch -> Watch : 1초 대기
  else 최근 60초 장애가 3건
    Watch -> Logs : 차단 리포트 저장
  end
end
Watch -> Watch : 파일과 파이프 닫기, 잠금 해제
Watch --> User : 종료 코드 3
@enduml
~~~
