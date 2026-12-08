import os
import subprocess
import sys
import tempfile
from abc import ABC, abstractmethod
from dataclasses import dataclass
from pathlib import Path
from typing import Protocol


@dataclass(frozen=True)
class RunOutcome:
    returncode: int
    output: str
    framebuffer_path: Path


@dataclass(frozen=True)
class RuntimeInvocation:
    cli: Path
    fap: Path
    input_script: str
    timeout_seconds: float = 60.0


class InvocationRunner(ABC):
    @abstractmethod
    def run(self, invocation: RuntimeInvocation, workdir: Path) -> RunOutcome:
        ...


class SubprocessInvocationRunner(InvocationRunner):
    def run(self, invocation: RuntimeInvocation, workdir: Path) -> RunOutcome:
        framebuffer_path: Path = workdir / "framebuffer.pbm"
        env: dict[str, str] = dict(os.environ)
        env["NARVAL_INPUT_SCRIPT"] = invocation.input_script
        env["NARVAL_FB_OUT"] = str(framebuffer_path)
        completed: subprocess.CompletedProcess[str] = subprocess.run(
            [str(invocation.cli), "run", str(invocation.fap)],
            env=env,
            check=False,
            capture_output=True,
            text=True,
            timeout=invocation.timeout_seconds,
        )
        return RunOutcome(
            returncode=completed.returncode,
            output=completed.stdout + completed.stderr,
            framebuffer_path=framebuffer_path,
        )


class Expectation(ABC):
    @abstractmethod
    def check(self, outcome: RunOutcome) -> str | None:
        ...


class ExitCodeExpectation(Expectation):
    def check(self, outcome: RunOutcome) -> str | None:
        if outcome.returncode != 0:
            return f"exit code {outcome.returncode}"
        return None


class OutputContainsExpectation(Expectation):
    def __init__(self, needle: str, description: str) -> None:
        self._needle: str = needle
        self._description: str = description

    def check(self, outcome: RunOutcome) -> str | None:
        if self._needle not in outcome.output:
            return self._description
        return None


class FramebufferExpectation(Expectation):
    def check(self, outcome: RunOutcome) -> str | None:
        if not outcome.framebuffer_path.is_file():
            return "framebuffer export missing"
        data: bytes = outcome.framebuffer_path.read_bytes()
        if not data.startswith(b"P4\n128 64\n"):
            return "framebuffer has invalid PBM header"
        pixels: bytes = data.split(b"\n", 2)[2]
        nonzero: int = sum(1 for byte in pixels if byte != 0)
        if nonzero == 0:
            return "framebuffer is blank"
        return None


class Verdict(Protocol):
    def report(self, failures: list[str], outcome: RunOutcome) -> int:
        ...


@dataclass
class ConsoleVerdict:
    def report(self, failures: list[str], outcome: RunOutcome) -> int:
        if failures:
            print("tetris integration FAILED:")
            for failure in failures:
                print(f"  - {failure}")
            print("--- output ---")
            print(outcome.output[-2000:])
            return 1
        print("tetris integration OK: input processed, clean exit,"
              " non-blank framebuffer")
        return 0


@dataclass
class IntegrationScenario:
    runner: InvocationRunner
    expectations: list[Expectation]
    verdict: ConsoleVerdict

    def execute(self, invocation: RuntimeInvocation) -> int:
        with tempfile.TemporaryDirectory() as tmp:
            outcome: RunOutcome = self.runner.run(invocation, Path(tmp))
            failures: list[str] = []
            for expectation in self.expectations:
                failure: str | None = expectation.check(outcome)
                if failure is not None:
                    failures.append(failure)
            return self.verdict.report(failures, outcome)


def build_scenario() -> IntegrationScenario:
    return IntegrationScenario(
        runner=SubprocessInvocationRunner(),
        expectations=[
            ExitCodeExpectation(),
            OutputContainsExpectation(
                "input: slice 5", "input injection was not logged"
            ),
            OutputContainsExpectation("finished", "runtime did not finish"),
            OutputContainsExpectation("return=0", "entrypoint did not return 0"),
            FramebufferExpectation(),
        ],
        verdict=ConsoleVerdict(),
    )


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print("usage: tetris_run.py <narval-cli> <test-data-dir>", file=sys.stderr)
        return 2
    cli: Path = Path(argv[1])
    fap: Path = Path(argv[2]) / "tetris.fap"
    if not fap.is_file():
        print(f"fixture missing: {fap}", file=sys.stderr)
        return 2
    invocation: RuntimeInvocation = RuntimeInvocation(
        cli=cli,
        fap=fap,
        input_script="5:back:long",
    )
    return build_scenario().execute(invocation)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
