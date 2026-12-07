"""Метрики ЛР5 з UART-логу.

Використання:
    python3 scripts/lab5_stats.py docs/metrics/lab5_btn.log [інші логи]

Спільна частина (TICK, джитер, затримка кнопки, LOAD, температура, UART) -
та сама функція, що й для ЛР3 / ЛР4 (lab3_stats.py), щоб три прошивки
рахувались однаково.  Далі - останні результати вимірювальних команд
(STAT, QSTAT, STACK, TASKS, CSWITCH, BUSLOAD ...) і відмови / помилки.
"""
import collections
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lab3_stats  # noqa: E402

SINGLE = ("CSWITCH", "BUSLOAD done", "INVERT started", "STARVE done", "QFLOOD",
          "JOURNAL written", "BUSWAIT", "SENSOR ok", "BUS xfers", "BUTTON ignored",
          "HEAP free")
EVENT = re.compile(r"(SENSOR (fault|recovered)|BUS (fault|recovered)|FATAL|ERR |"
                   r"EVT .*name=(capture_cancelled|late_capture_done))")


def last_group(lines, key):
    """Останній повний вивід команди: нова група, коли ключ (ім'я задачі /
    черги) повторюється."""
    groups, cur, seen = [], [], set()
    for line in lines:
        k = key(line)
        if k in seen:
            groups.append(cur)
            cur, seen = [], set()
        cur.append(line)
        seen.add(k)
    if cur:
        groups.append(cur)
    return groups[-1] if groups else []


def lab5_part(path):
    stats, single = {}, {}
    stack, qstat, tasks = [], [], []
    events = collections.Counter()
    in_tasks = False

    with open(path, encoding="utf-8", errors="replace") as f:
        for raw in f:
            if raw.startswith("  "):     # рядки HELP
                continue
            line = raw.strip()
            if line.startswith("TASKS runtime"):
                tasks, in_tasks = [], True
                continue
            if line.startswith("TASKS list"):
                in_tasks = False
                continue
            if in_tasks and "\t" in raw:
                tasks.append(line)
                continue
            m = re.match(r"STAT name=(\S+)", line)
            if m:
                stats[m.group(1)] = line
            elif line.startswith("STACK task="):
                stack.append(line)
            elif line.startswith(("QUEUE ", "DEFER ", "POOL ", "LOST ", "CAMERA ")):
                qstat.append(line)
            elif EVENT.match(line):
                events[line] += 1
            for key in SINGLE:
                if line.startswith(key):
                    single[key] = line

    print("  -- ЛР5 --")
    for line in list(stats.values()) + list(single.values()):
        print(f"  {line}")
    q = last_group(qstat, lambda s: s.split(" max_used")[0].split(" min_free")[0])
    if q:
        print("  QSTAT (останній):")
        for line in q:
            print(f"    {line}")
    s = last_group(stack, lambda s: s.split()[1])
    if s:
        print("  STACK (останній):")
        for line in s:
            print(f"    {line}")
    if tasks:
        print("  TASKS runtime (останній):")
        for line in tasks:
            print(f"    {line}")
    if events:
        print(f"  відмови / помилки ({sum(events.values())}):")
        for line, n in events.most_common(20):
            print(f"    {n:5d} x {line}")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    for p in sys.argv[1:]:
        lab3_stats.analyze(p)
        lab5_part(p)
