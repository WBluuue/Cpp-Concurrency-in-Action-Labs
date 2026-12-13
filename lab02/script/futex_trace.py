"""Count futex syscall entries and matching results from strace -f output."""

import re


COUNTS = (
    "futex_calls", "futex_wait_calls", "futex_wake_calls", "futex_other_calls",
    "wait_eagain", "wake_zero", "wake_positive", "wake_return_sum", "other_errors",
    "incomplete_calls", "unmatched_resumes",
)
PID = re.compile(r"^\s*(?:\[pid\s+(\d+)\]\s+|(\d+)\s+)?")
ENTRY = re.compile(r"^futex(?:_time64)?\(")
OPERATION = re.compile(r"^futex(?:_time64)?\([^,]*,\s*(FUTEX_[A-Z0-9_]+)")
RESUME = re.compile(r"^<\.\.\. futex(?:_time64)? resumed>")
RESULT = re.compile(r"\)\s+=\s+(-?\d+|\?)(?:\s+([A-Z][A-Z0-9_]*))?")


def count_futex(lines):
    counts = dict.fromkeys(COUNTS, 0)
    pending = {}

    def record_result(kind, text):
        result = RESULT.search(text)
        if result is None:
            counts["incomplete_calls"] += 1
            return
        value, error = result.groups()
        if value == "?" or int(value) < 0:
            counts["wait_eagain" if kind == "wait" and error == "EAGAIN" else "other_errors"] += 1
        elif kind == "wake":
            returned = int(value)
            counts["wake_positive" if returned else "wake_zero"] += 1
            counts["wake_return_sum"] += returned

    for line in lines:
        prefix = PID.match(line)
        pid = prefix[1] or prefix[2]
        text = line[prefix.end():].strip()
        if RESUME.match(text):
            kind = pending.pop(pid, None)
            if kind is None:
                counts["unmatched_resumes"] += 1
            else:
                record_result(kind, text)
        elif ENTRY.match(text):
            if pid in pending:
                counts["incomplete_calls"] += 1
                del pending[pid]
            operation = OPERATION.match(text)
            name = operation[1] if operation else ""
            kind = "wait" if name.startswith("FUTEX_WAIT") else "wake" if name.startswith("FUTEX_WAKE") else "other"
            counts["futex_calls"] += 1
            counts[f"futex_{kind}_calls"] += 1
            if text.endswith("<unfinished ...>"):
                pending[pid] = kind
            else:
                record_result(kind, text)
    counts["incomplete_calls"] += len(pending)
    return counts
