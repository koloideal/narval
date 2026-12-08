import json
import os
import subprocess
import sys
from abc import ABC, abstractmethod
from collections import Counter
from collections.abc import Iterable
from dataclasses import dataclass
from pathlib import Path
from typing import TypeVar


@dataclass(frozen=True)
class CompatibilityReport:
    path: Path
    level: str
    implemented: int
    stubbed: int
    missing: int
    missing_symbols: tuple[str, ...]
    total_imports: int


@dataclass(frozen=True)
class CorpusStatistics:
    analyzed: int
    failed: int
    levels: Counter[str]
    missing_histogram: Counter[str]
    loadable_paths: tuple[Path, ...]


class CorpusScanner(ABC):
    @abstractmethod
    def scan(self) -> list[Path]: ...


class RecursiveFapScanner(CorpusScanner):
    def __init__(self, root: Path) -> None:
        self._root: Path = root

    def scan(self) -> list[Path]:
        return sorted(self._root.rglob("*.fap"))


T = TypeVar("T")


def coerced(value: object, expected: type[T], default: T) -> T:
    return value if isinstance(value, expected) else default


@dataclass(frozen=True)
class CliReportPayload:
    level: str
    implemented: int
    stubbed: int
    missing: int
    missing_symbols: tuple[str, ...]
    total_imports: int

    @classmethod
    def parse(cls, raw: str) -> "CliReportPayload | None":
        try:
            data: object = json.loads(raw)
        except json.JSONDecodeError:
            return None
        if not isinstance(data, dict):
            return None
        symbols_raw = data.get("missing_symbols")
        return cls(
            level=coerced(data.get("level"), str, "unknown"),
            implemented=coerced(data.get("implemented"), int, 0),
            stubbed=coerced(data.get("stubbed"), int, 0),
            missing=coerced(data.get("missing"), int, 0),
            missing_symbols=(
                tuple(item for item in symbols_raw if isinstance(item, str))
                if isinstance(symbols_raw, list)
                else ()
            ),
            total_imports=coerced(data.get("total_imports"), int, 0),
        )


class ReportSource(ABC):
    @abstractmethod
    def analyze(self, fap: Path) -> CompatibilityReport | None: ...


class NarvalCliReportSource(ReportSource):
    def __init__(self, binary: Path, timeout_seconds: float = 20.0) -> None:
        self._binary: Path = binary
        self._timeout: float = timeout_seconds

    def analyze(self, fap: Path) -> CompatibilityReport | None:
        try:
            completed: subprocess.CompletedProcess[str] = subprocess.run(
                [str(self._binary), "info", str(fap), "--json"],
                check=False,
                capture_output=True,
                text=True,
                timeout=self._timeout,
            )
        except subprocess.TimeoutExpired:
            return None
        if completed.returncode != 0 or not completed.stdout.startswith("{"):
            return None
        payload = CliReportPayload.parse(completed.stdout)
        if payload is None:
            return None
        return CompatibilityReport(
            path=fap,
            level=payload.level,
            implemented=payload.implemented,
            stubbed=payload.stubbed,
            missing=payload.missing,
            missing_symbols=payload.missing_symbols,
            total_imports=payload.total_imports,
        )


class StatisticsAggregator(ABC):
    @abstractmethod
    def aggregate(
        self, reports: Iterable[CompatibilityReport], failures: int
    ) -> CorpusStatistics: ...


class HistogramAggregator(StatisticsAggregator):
    def aggregate(
        self, reports: Iterable[CompatibilityReport], failures: int
    ) -> CorpusStatistics:
        levels: Counter[str] = Counter()
        histogram: Counter[str] = Counter()
        loadable: list[Path] = []
        analyzed: int = 0
        for report in reports:
            analyzed += 1
            levels[report.level] += 1
            for symbol in report.missing_symbols:
                histogram[symbol] += 1
            if report.missing == 0:
                loadable.append(report.path)
        return CorpusStatistics(
            analyzed=analyzed,
            failed=failures,
            levels=levels,
            missing_histogram=histogram,
            loadable_paths=tuple(loadable),
        )


class StatisticsRenderer(ABC):
    @abstractmethod
    def render(self, statistics: CorpusStatistics) -> str: ...


class MarkdownStatisticsRenderer(StatisticsRenderer):
    def __init__(self, histogram_limit: int = 40) -> None:
        self._histogram_limit: int = histogram_limit

    def render(self, statistics: CorpusStatistics) -> str:
        lines: list[str] = []
        lines.append(
            f"## corpus compatibility: {statistics.analyzed} analyzed,"
            f" {statistics.failed} failed to parse"
        )
        lines.append("")
        lines.append("### levels")
        for level, count in statistics.levels.most_common():
            share: float = count / max(statistics.analyzed, 1) * 100.0
            lines.append(f"  {level:24s} {count:5d}  ({share:.1f}%)")
        lines.append("")
        lines.append(
            f"### fully loadable (no missing imports): {len(statistics.loadable_paths)}"
        )
        lines.extend(f"  {path.name}" for path in statistics.loadable_paths)
        lines.append("")
        lines.append("### missing symbol histogram (all)")
        for symbol, count in statistics.missing_histogram.most_common(
            self._histogram_limit
        ):
            lines.append(f"  {count:6d}  {symbol}")
        return "\n".join(lines) + "\n"


@dataclass
class CorpusAnalysis:
    scanner: CorpusScanner
    source: ReportSource
    aggregator: StatisticsAggregator
    renderer: StatisticsRenderer
    progress_every: int = 100

    def run(self) -> str:
        faps: list[Path] = self.scanner.scan()
        print(f"corpus: {len(faps)} fap files", file=sys.stderr)
        reports: list[CompatibilityReport] = []
        failures: int = 0
        for index, fap in enumerate(faps):
            if index % self.progress_every == 0:
                print(f"progress: {index}/{len(faps)}", file=sys.stderr)
            report: CompatibilityReport | None = self.source.analyze(fap)
            if report is None:
                failures += 1
            else:
                reports.append(report)
        statistics: CorpusStatistics = self.aggregator.aggregate(reports, failures)
        return self.renderer.render(statistics)


def main(argv: list[str]) -> int:
    binary: Path = Path(argv[1]) if len(argv) > 1 else Path("build/unicorn/narval")
    cache_home = Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache"))
    fallback = str(cache_home / "narval-fap-corpus" / "resources" / "apps")
    corpus_root: Path = (
        Path(argv[2])
        if len(argv) > 2
        else Path(os.environ.get("NARVAL_FAP_CORPUS", fallback))
    )
    analysis: CorpusAnalysis = CorpusAnalysis(
        scanner=RecursiveFapScanner(corpus_root),
        source=NarvalCliReportSource(binary),
        aggregator=HistogramAggregator(),
        renderer=MarkdownStatisticsRenderer(),
    )
    sys.stdout.write(analysis.run())
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
