"""Standalone performance profile benchmarking, SVG rendering, and Wiki generation."""

from .schema import (
    BENCHMARK_RESOLUTIONS,
    DEFAULT_REFRESH_HZ,
    DEFAULT_RESOLUTION,
    IdleMeasurement,
    MeasurementsDocument,
    ResolutionMeasurement,
    StyleMetadata,
    StyleProfile,
    StyleSummary,
    build_summary,
    load_measurements,
    load_schema_styles,
    load_style_metadata,
    save_measurements,
    validate_measurements,
)

__all__ = [
    "BENCHMARK_RESOLUTIONS",
    "DEFAULT_REFRESH_HZ",
    "DEFAULT_RESOLUTION",
    "IdleMeasurement",
    "MeasurementsDocument",
    "ResolutionMeasurement",
    "StyleMetadata",
    "StyleProfile",
    "StyleSummary",
    "build_summary",
    "load_measurements",
    "load_schema_styles",
    "load_style_metadata",
    "save_measurements",
    "validate_measurements",
]
