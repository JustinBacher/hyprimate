"""Schema, validation, and frame-budget math for Hyprimate performance profiles."""

from __future__ import annotations

from dataclasses import dataclass
import json
import math
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_SCHEMA_PATH = ROOT / "config/settings.json"
DEFAULT_METADATA_PATH = Path(__file__).resolve().parent / "style_metadata.json"
DEFAULT_MEASUREMENTS_PATH = Path(__file__).resolve().parent / "measurements.json"

SCHEMA_VERSION = 1
DEFAULT_RESOLUTION = "1080p"
DEFAULT_REFRESH_HZ = 60

BENCHMARK_RESOLUTIONS: tuple[tuple[str, int, int], ...] = (
    ("1080p", 1920, 1080),
    ("1440p", 2560, 1440),
    ("4K", 3840, 2160),
)
RESOLUTION_LABELS: tuple[str, ...] = tuple(label for label, _, _ in BENCHMARK_RESOLUTIONS)
RESOLUTION_DIMENSIONS: dict[str, tuple[int, int]] = {
    label: (width, height) for label, width, height in BENCHMARK_RESOLUTIONS
}

# Objective thresholds for detecting resolution sensitivity from 1080p -> 4K measurements.
RESOLUTION_SENSITIVE_GPU_DELTA_PCT_GROWTH = 4.0
RESOLUTION_SENSITIVE_CPU_DELTA_PCT_GROWTH = 5.0
RESOLUTION_SENSITIVE_GPU_RATIO = 2.0
RESOLUTION_SENSITIVE_GPU_MIN_GROWTH_WITH_RATIO = 2.5


def _is_finite_number(value: Any) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def _require_non_negative(value: Any, label: str) -> float:
    if not _is_finite_number(value) or float(value) < 0.0:
        raise ValueError(f"{label} must be a non-negative finite number, got {value!r}")
    return float(value)


def style_title(style: str) -> str:
    return style.replace("_", " ").title()


def style_slug(style: str) -> str:
    return style.replace("_", "-")


def style_wiki_page(style: str) -> str:
    return f"{style_title(style).replace(' ', '-')}.md"


def load_schema_styles(schema_path: Path = DEFAULT_SCHEMA_PATH) -> dict[str, tuple[str, ...]]:
    """Return canonical window and workspace styles declared in config/settings.json."""
    settings = json.loads(schema_path.read_text(encoding="utf-8"))
    by_path = {item["path"]: item for item in settings}
    result: dict[str, tuple[str, ...]] = {}
    for domain in ("window", "workspace"):
        selector = by_path.get(f"{domain}.style")
        if selector is None or not isinstance(selector.get("choices"), list) or not selector["choices"]:
            raise ValueError(f"{schema_path} is missing non-empty {domain}.style choices")
        result[domain] = tuple(selector["choices"])
    return result


def load_schema_paths(schema_path: Path = DEFAULT_SCHEMA_PATH) -> set[str]:
    settings = json.loads(schema_path.read_text(encoding="utf-8"))
    return {item["path"] for item in settings}


@dataclass(frozen=True)
class StyleMetadata:
    style: str
    domain: str
    title: str
    slug: str
    preview_file: str
    description: str
    quality_settings: tuple[str, ...]
    window_size_sensitive: bool
    worker_threaded: bool
    capture_pass: bool


def load_style_metadata(
    metadata_path: Path = DEFAULT_METADATA_PATH,
    schema_path: Path = DEFAULT_SCHEMA_PATH,
) -> dict[str, StyleMetadata]:
    raw = json.loads(metadata_path.read_text(encoding="utf-8"))
    schema_styles = load_schema_styles(schema_path)
    schema_paths = load_schema_paths(schema_path)
    expected: dict[str, str] = {}
    for domain, styles in schema_styles.items():
        for style in styles:
            expected[style] = domain

    missing = sorted(set(expected) - set(raw))
    extra = sorted(set(raw) - set(expected))
    if missing:
        raise ValueError(f"{metadata_path} is missing metadata for styles: {', '.join(missing)}")
    if extra:
        raise ValueError(f"{metadata_path} contains unknown styles: {', '.join(extra)}")

    metadata: dict[str, StyleMetadata] = {}
    for style, domain in expected.items():
        entry = raw[style]
        if entry.get("domain") != domain:
            raise ValueError(f"{metadata_path}:{style} domain mismatch: {entry.get('domain')!r} != {domain!r}")
        description = str(entry.get("description", "")).strip()
        if not description:
            raise ValueError(f"{metadata_path}:{style} description must be non-empty")
        quality_settings = tuple(entry.get("quality_settings", ()))
        for setting in quality_settings:
            if setting not in schema_paths:
                raise ValueError(f"{metadata_path}:{style} references unknown setting {setting!r}")
        metadata[style] = StyleMetadata(
            style=style,
            domain=domain,
            title=str(entry.get("title") or style_title(style)),
            slug=str(entry.get("slug") or style_slug(style)),
            preview_file=str(entry.get("preview_file") or f"docs/media/previews/{style_slug(style)}.webp"),
            description=description,
            quality_settings=quality_settings,
            window_size_sensitive=bool(entry.get("window_size_sensitive", False)),
            worker_threaded=bool(entry.get("worker_threaded", False)),
            capture_pass=bool(entry.get("capture_pass", False)),
        )
    return metadata


@dataclass(frozen=True)
class ResolutionMeasurement:
    """Standardized timings and memory deltas for one animation at one output resolution."""

    resolution: str
    width: int
    height: int
    refresh_hz: float
    stock_cpu_ms: float
    stock_gpu_ms: float
    delta_cpu_ms: float
    delta_gpu_ms: float
    delta_ram_mb: float
    delta_vram_mb: float
    worker_cpu_ms: float = 0.0
    samples: int = 0

    @property
    def frame_budget_ms(self) -> float:
        return 1000.0 / self.refresh_hz

    @property
    def stock_cpu_pct(self) -> float:
        return (self.stock_cpu_ms / self.frame_budget_ms) * 100.0

    @property
    def delta_cpu_pct(self) -> float:
        return (self.delta_cpu_ms / self.frame_budget_ms) * 100.0

    @property
    def stock_gpu_pct(self) -> float:
        return (self.stock_gpu_ms / self.frame_budget_ms) * 100.0

    @property
    def delta_gpu_pct(self) -> float:
        return (self.delta_gpu_ms / self.frame_budget_ms) * 100.0

    def to_dict(self) -> dict[str, Any]:
        return {
            "width": self.width,
            "height": self.height,
            "refresh_hz": self.refresh_hz,
            "stock_cpu_ms": round(self.stock_cpu_ms, 4),
            "stock_gpu_ms": round(self.stock_gpu_ms, 4),
            "delta_cpu_ms": round(self.delta_cpu_ms, 4),
            "delta_gpu_ms": round(self.delta_gpu_ms, 4),
            "worker_cpu_ms": round(self.worker_cpu_ms, 4),
            "delta_ram_mb": round(self.delta_ram_mb, 3),
            "delta_vram_mb": round(self.delta_vram_mb, 3),
            "samples": self.samples,
        }


@dataclass(frozen=True)
class StyleProfile:
    style: str
    domain: str
    measurements: dict[str, ResolutionMeasurement]
    workload: str = ""

    def at(self, resolution: str = DEFAULT_RESOLUTION) -> ResolutionMeasurement:
        return self.measurements[resolution]

    def to_dict(self) -> dict[str, Any]:
        return {
            "domain": self.domain,
            "workload": self.workload,
            "resolutions": {
                label: self.measurements[label].to_dict()
                for label in RESOLUTION_LABELS
                if label in self.measurements
            },
        }


@dataclass(frozen=True)
class IdleMeasurement:
    """Standardized idle base-engine overhead (plugin loaded, zero animations active)."""

    resolution: str
    width: int
    height: int
    refresh_hz: float
    stock_cpu_ms: float
    stock_gpu_ms: float
    delta_cpu_ms: float
    delta_gpu_ms: float
    delta_ram_mb: float
    delta_vram_mb: float
    samples: int = 0

    @property
    def frame_budget_ms(self) -> float:
        return 1000.0 / self.refresh_hz

    @property
    def stock_cpu_pct(self) -> float:
        return (self.stock_cpu_ms / self.frame_budget_ms) * 100.0

    @property
    def delta_cpu_pct(self) -> float:
        return (self.delta_cpu_ms / self.frame_budget_ms) * 100.0

    @property
    def stock_gpu_pct(self) -> float:
        return (self.stock_gpu_ms / self.frame_budget_ms) * 100.0

    @property
    def delta_gpu_pct(self) -> float:
        return (self.delta_gpu_ms / self.frame_budget_ms) * 100.0

    def to_dict(self) -> dict[str, Any]:
        return {
            "resolution": self.resolution,
            "width": self.width,
            "height": self.height,
            "refresh_hz": self.refresh_hz,
            "stock_cpu_ms": round(self.stock_cpu_ms, 4),
            "stock_gpu_ms": round(self.stock_gpu_ms, 4),
            "delta_cpu_ms": round(self.delta_cpu_ms, 4),
            "delta_gpu_ms": round(self.delta_gpu_ms, 4),
            "delta_ram_mb": round(self.delta_ram_mb, 3),
            "delta_vram_mb": round(self.delta_vram_mb, 3),
            "samples": self.samples,
        }


@dataclass(frozen=True)
class MeasurementsDocument:
    schema_version: int
    recorded_at: str
    git_commit: str
    environment: dict[str, Any]
    methodology: dict[str, Any]
    styles: dict[str, StyleProfile]
    idle: IdleMeasurement | None = None

    def to_dict(self) -> dict[str, Any]:
        payload: dict[str, Any] = {
            "schema_version": self.schema_version,
            "recorded_at": self.recorded_at,
            "git_commit": self.git_commit,
            "environment": self.environment,
            "methodology": self.methodology,
        }
        if self.idle is not None:
            payload["idle"] = self.idle.to_dict()
        payload["styles"] = {style: profile.to_dict() for style, profile in self.styles.items()}
        return payload


@dataclass(frozen=True)
class StyleSummary:
    """Resolved, render-ready data derived from benchmark measurements + metadata."""

    style: str
    domain: str
    title: str
    slug: str
    wiki_page: str
    preview_file: str
    description: str
    resolution_sensitive: bool
    conditions: tuple[str, ...]
    resolutions: dict[str, ResolutionMeasurement]
    reference_resolution: str = DEFAULT_RESOLUTION

    @property
    def reference(self) -> ResolutionMeasurement:
        return self.resolutions[self.reference_resolution]


def is_resolution_sensitive(profile: StyleProfile) -> bool:
    """Detect frame-budget resolution sensitivity objectively from 1080p vs 4K measurements."""
    if "1080p" not in profile.measurements or "4K" not in profile.measurements:
        return False
    base = profile.measurements["1080p"]
    high = profile.measurements["4K"]
    gpu_growth = high.delta_gpu_pct - base.delta_gpu_pct
    cpu_growth = high.delta_cpu_pct - base.delta_cpu_pct
    if gpu_growth >= RESOLUTION_SENSITIVE_GPU_DELTA_PCT_GROWTH:
        return True
    if cpu_growth >= RESOLUTION_SENSITIVE_CPU_DELTA_PCT_GROWTH:
        return True
    if (
        gpu_growth >= RESOLUTION_SENSITIVE_GPU_MIN_GROWTH_WITH_RATIO
        and base.delta_gpu_pct > 0.0
        and (high.delta_gpu_pct / base.delta_gpu_pct) >= RESOLUTION_SENSITIVE_GPU_RATIO
    ):
        return True
    return False


def derive_conditions(profile: StyleProfile, meta: StyleMetadata, resolution_sensitive: bool) -> tuple[str, ...]:
    """Derive concise, factual cost-driver condition tags (max 3)."""
    conditions: list[str] = []
    if resolution_sensitive:
        conditions.append("Resolution-sensitive")
    if meta.quality_settings:
        conditions.append("Quality-sensitive")
    has_worker = meta.worker_threaded or any(m.worker_cpu_ms > 0.05 for m in profile.measurements.values())
    if has_worker:
        conditions.append("Worker-threaded")
    if meta.window_size_sensitive and len(conditions) < 3:
        conditions.append("Window-size-sensitive")
    if meta.capture_pass and len(conditions) < 3:
        conditions.append("Capture pass")
    return tuple(conditions[:3])


def build_summary(profile: StyleProfile, meta: StyleMetadata) -> StyleSummary:
    res_sensitive = is_resolution_sensitive(profile)
    conditions = derive_conditions(profile, meta, res_sensitive)
    return StyleSummary(
        style=profile.style,
        domain=profile.domain,
        title=meta.title,
        slug=meta.slug,
        wiki_page=style_wiki_page(profile.style),
        preview_file=meta.preview_file,
        description=meta.description,
        resolution_sensitive=res_sensitive,
        conditions=conditions,
        resolutions=profile.measurements,
    )


def format_pct(value: float) -> str:
    """Format additional frame-budget consumption percentage cleanly."""
    if value <= 0.0:
        return "+0%"
    if value < 0.5:
        return "<1%"
    return f"+{int(round(value))}%"


def format_mb(value: float) -> str:
    """Format additional memory consumption in MB cleanly."""
    if value <= 0.0:
        return "+0 MB"
    if value < 1.0:
        return "<1 MB"
    return f"+{int(round(value))} MB"


def parse_measurements(raw: dict[str, Any]) -> MeasurementsDocument:
    if not isinstance(raw, dict):
        raise ValueError("measurements document must be a JSON object")
    version = raw.get("schema_version")
    if version != SCHEMA_VERSION:
        raise ValueError(f"unsupported measurements schema_version {version!r}; expected {SCHEMA_VERSION}")
    styles_raw = raw.get("styles")
    if not isinstance(styles_raw, dict) or not styles_raw:
        raise ValueError("measurements document must contain a non-empty 'styles' mapping")

    styles: dict[str, StyleProfile] = {}
    for style, entry in styles_raw.items():
        if not isinstance(entry, dict):
            raise ValueError(f"style {style!r} entry must be an object")
        domain = entry.get("domain")
        if domain not in ("window", "workspace"):
            raise ValueError(f"style {style!r} has invalid domain {domain!r}")
        res_raw = entry.get("resolutions")
        if not isinstance(res_raw, dict) or not res_raw:
            raise ValueError(f"style {style!r} must have non-empty 'resolutions'")
        measurements: dict[str, ResolutionMeasurement] = {}
        for label in RESOLUTION_LABELS:
            if label not in res_raw:
                raise ValueError(f"style {style!r} is missing required resolution {label!r}")
            item = res_raw[label]
            expected_w, expected_h = RESOLUTION_DIMENSIONS[label]
            width = int(item.get("width", expected_w))
            height = int(item.get("height", expected_h))
            if (width, height) != (expected_w, expected_h):
                raise ValueError(
                    f"style {style!r} resolution {label!r} dimensions {(width, height)} != {(expected_w, expected_h)}"
                )
            refresh_hz = _require_non_negative(item.get("refresh_hz", DEFAULT_REFRESH_HZ), f"{style}.{label}.refresh_hz")
            if refresh_hz <= 0.0:
                raise ValueError(f"{style}.{label}.refresh_hz must be positive")
            samples = int(item.get("samples", 0))
            if samples < 0:
                raise ValueError(f"{style}.{label}.samples must be non-negative")
            measurements[label] = ResolutionMeasurement(
                resolution=label,
                width=width,
                height=height,
                refresh_hz=refresh_hz,
                stock_cpu_ms=_require_non_negative(item.get("stock_cpu_ms"), f"{style}.{label}.stock_cpu_ms"),
                stock_gpu_ms=_require_non_negative(item.get("stock_gpu_ms"), f"{style}.{label}.stock_gpu_ms"),
                delta_cpu_ms=_require_non_negative(item.get("delta_cpu_ms"), f"{style}.{label}.delta_cpu_ms"),
                delta_gpu_ms=_require_non_negative(item.get("delta_gpu_ms"), f"{style}.{label}.delta_gpu_ms"),
                worker_cpu_ms=_require_non_negative(item.get("worker_cpu_ms", 0.0), f"{style}.{label}.worker_cpu_ms"),
                delta_ram_mb=_require_non_negative(item.get("delta_ram_mb"), f"{style}.{label}.delta_ram_mb"),
                delta_vram_mb=_require_non_negative(item.get("delta_vram_mb"), f"{style}.{label}.delta_vram_mb"),
                samples=samples,
            )
        styles[style] = StyleProfile(
            style=style,
            domain=domain,
            workload=str(entry.get("workload", "")),
            measurements=measurements,
        )

    idle_measurement: IdleMeasurement | None = None
    idle_raw = raw.get("idle")
    if idle_raw is not None:
        if not isinstance(idle_raw, dict):
            raise ValueError("measurements 'idle' entry must be an object")
        res_label = str(idle_raw.get("resolution", DEFAULT_RESOLUTION))
        default_w, default_h = RESOLUTION_DIMENSIONS.get(res_label, (1920, 1080))
        refresh_hz = _require_non_negative(idle_raw.get("refresh_hz", DEFAULT_REFRESH_HZ), "idle.refresh_hz")
        if refresh_hz <= 0.0:
            raise ValueError("idle.refresh_hz must be positive")
        idle_samples = int(idle_raw.get("samples", 0))
        if idle_samples < 0:
            raise ValueError("idle.samples must be non-negative")
        idle_measurement = IdleMeasurement(
            resolution=res_label,
            width=int(idle_raw.get("width", default_w)),
            height=int(idle_raw.get("height", default_h)),
            refresh_hz=refresh_hz,
            stock_cpu_ms=_require_non_negative(idle_raw.get("stock_cpu_ms"), "idle.stock_cpu_ms"),
            stock_gpu_ms=_require_non_negative(idle_raw.get("stock_gpu_ms"), "idle.stock_gpu_ms"),
            delta_cpu_ms=_require_non_negative(idle_raw.get("delta_cpu_ms"), "idle.delta_cpu_ms"),
            delta_gpu_ms=_require_non_negative(idle_raw.get("delta_gpu_ms"), "idle.delta_gpu_ms"),
            delta_ram_mb=_require_non_negative(idle_raw.get("delta_ram_mb"), "idle.delta_ram_mb"),
            delta_vram_mb=_require_non_negative(idle_raw.get("delta_vram_mb"), "idle.delta_vram_mb"),
            samples=idle_samples,
        )

    return MeasurementsDocument(
        schema_version=version,
        recorded_at=str(raw.get("recorded_at", "")),
        git_commit=str(raw.get("git_commit", "")),
        environment=dict(raw.get("environment") or {}),
        methodology=dict(raw.get("methodology") or {}),
        styles=styles,
        idle=idle_measurement,
    )


def validate_measurements(
    doc: MeasurementsDocument,
    schema_path: Path = DEFAULT_SCHEMA_PATH,
    metadata_path: Path = DEFAULT_METADATA_PATH,
) -> dict[str, StyleSummary]:
    """Validate measurements against config/settings.json and style metadata, returning summaries."""
    schema_styles = load_schema_styles(schema_path)
    metadata = load_style_metadata(metadata_path, schema_path)
    expected_styles = [style for domain in ("window", "workspace") for style in schema_styles[domain]]
    missing = [style for style in expected_styles if style not in doc.styles]
    extra = sorted(set(doc.styles) - set(expected_styles))
    if missing:
        raise ValueError(f"measurements missing built-in styles: {', '.join(missing)}")
    if extra:
        raise ValueError(f"measurements contain unknown styles not in settings.json: {', '.join(extra)}")

    summaries: dict[str, StyleSummary] = {}
    for style in expected_styles:
        profile = doc.styles[style]
        meta = metadata[style]
        if profile.domain != meta.domain:
            raise ValueError(f"style {style!r} domain mismatch: {profile.domain!r} != {meta.domain!r}")
        summaries[style] = build_summary(profile, meta)
    return summaries


def load_measurements(path: Path = DEFAULT_MEASUREMENTS_PATH) -> MeasurementsDocument:
    return parse_measurements(json.loads(path.read_text(encoding="utf-8")))


def save_measurements(doc: MeasurementsDocument, path: Path = DEFAULT_MEASUREMENTS_PATH) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(doc.to_dict(), indent=2) + "\n", encoding="utf-8")
