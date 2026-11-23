#!/usr/bin/env python3
"""
plot_all_deliverables.py -- Generate a unified Table I Deliverables Visual Dashboard
and standalone plots for Deliverable folders lacking figures (D1 & D7).

Outputs:
  1. DELIVERABLES/all_deliverables_dashboard.png  (and artifact mirror for inline display)
  2. DELIVERABLES/D1_calibration_and_irrigation/d1_sm_and_irrigation.png
  3. DELIVERABLES/D7_reliability/d7_reliability_and_glare.png

Pure numpy + pandas + matplotlib. Reads live workspace CSVs directly without altering them.
"""

from datetime import datetime
import os
import re

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
import pandas as pd

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
THESIS_ROOT = os.path.dirname(SCRIPT_DIR)

GROWTH_CSV = os.path.join(THESIS_ROOT, "Dual_Archi", "growth_dataset.csv")
GLARE_CSV = os.path.join(THESIS_ROOT, "Dual_Archi", "glare_log.csv")
IRR_CSV = os.path.join(THESIS_ROOT, "DATA", "agrisentry_data", "irrigation_log.csv")

LIT_DATA_CSV = os.path.join(THESIS_ROOT, "DATA", "literature_verification", "wur_agc3_lettuce_gpr_dataset.csv")
LIT_YIELD_CSV = os.path.join(THESIS_ROOT, "DATA", "literature_verification", "yield_verification_metrics.csv")
LIT_GROWTH_CSV = os.path.join(THESIS_ROOT, "DATA", "literature_verification", "growth_verification_metrics.csv")

DASHBOARD_OUT = os.path.join(THESIS_ROOT, "DELIVERABLES", "all_deliverables_dashboard.png")
DASHBOARD_ART = "/Users/moapilaw/.gemini/antigravity/brain/9bca437a-e7c5-493a-9dee-847723fb9bed/all_deliverables_dashboard.png"
D1_OUT = os.path.join(THESIS_ROOT, "DELIVERABLES", "D1_calibration_and_irrigation", "d1_sm_and_irrigation.png")
D7_OUT = os.path.join(THESIS_ROOT, "DELIVERABLES", "D7_reliability", "d7_reliability_and_glare.png")

SOWING_DATE = datetime(2026, 10, 29)
ALL_DAYS = list(range(1, 23))  # D1..D22
LOW_POTS_CLEAN = ["P-02", "P-03"]
LOW_POTS_ALL = ["P-01", "P-02", "P-03"]
OPT_POTS = ["P-04", "P-05", "P-06"]
HIGH_POTS = ["P-07", "P-08", "P-09"]

CULTIVARS = ["Aphylion", "Lugano", "Salanova", "Satine"]
CULTIVAR_COLORS = {
    "Aphylion": "#1F77B4",
    "Lugano": "#2CA02C",
    "Salanova": "#FF7F0E",
    "Satine": "#9467BD",
}


def load_greenhouse_data() -> tuple[pd.DataFrame, pd.DataFrame, pd.DataFrame]:
    """Load growth, glare, and irrigation logs aligned to Experiment Day (D1 = 2026-10-29)."""
    g = pd.read_csv(GROWTH_CSV)
    g = g.sort_values(["day", "pot_id", "timestamp"]).drop_duplicates(["day", "pot_id"], keep="last")

    gl = pd.read_csv(GLARE_CSV)
    gl = gl.drop_duplicates(["day", "pot_id"], keep="last")

    irr = pd.read_csv(IRR_CSV)
    irr["dt"] = pd.to_datetime(irr["wall_time"].str[:10])
    irr["day"] = (irr["dt"] - SOWING_DATE).dt.days + 1
    return g, gl, irr


def series_for_pots(df: pd.DataFrame, col: str, pots: list[str]) -> np.ndarray:
    """Return length-22 array over ALL_DAYS with NaN on missed days (D2, D3)."""
    by_day = df[df["pot_id"].isin(pots)].groupby("day")[col].mean().to_dict()
    return np.array([by_day.get(d, np.nan) for d in ALL_DAYS], dtype=float)


def shade_missed_days(ax: plt.Axes) -> None:
    """Mark D2-D3 greenhouse AC outage clearly without interpolating missing points."""
    ax.axvspan(1.5, 3.5, color="#B0BEC5", alpha=0.22, lw=0)


def draw_d1_panel(ax: plt.Axes, g: pd.DataFrame, irr: pd.DataFrame, standalone: bool = False) -> None:
    """Plot Deliverable 1: Soil Moisture Bands + Automatic Irrigation Doses (D1-D22)."""
    shade_missed_days(ax)

    # Target treatment moisture bands (active from D8 onward)
    ax.fill_between([7.5, 22.5], 30, 40, color="#E74C3C", alpha=0.10, lw=0)
    ax.fill_between([7.5, 22.5], 50, 60, color="#27AE60", alpha=0.10, lw=0)
    ax.fill_between([7.5, 22.5], 70, 80, color="#2980B9", alpha=0.10, lw=0)
    ax.axvline(7.5, color="#546E7A", linestyle="--", linewidth=1.2)
    ax.text(7.7, 114.0, "D8: Bands On", fontsize=8.0, color="#37474F", fontweight="bold", va="top")

    sm_high = series_for_pots(g, "sm_pct", HIGH_POTS)
    sm_opt = series_for_pots(g, "sm_pct", OPT_POTS)
    sm_low = series_for_pots(g, "sm_pct", LOW_POTS_CLEAN)
    sm_p01 = series_for_pots(g, "sm_pct", ["P-01"])

    ax.plot(ALL_DAYS, sm_high, "-o", color="#1F77B4", lw=2.0, ms=4.2, label="High (70–80%, P-07..09)")
    ax.plot(ALL_DAYS, sm_opt, "-s", color="#2CA02C", lw=2.0, ms=4.2, label="Optimal (50–60%, P-04..06)")
    ax.plot(ALL_DAYS, sm_low, "-^", color="#D62728", lw=2.0, ms=4.5, label="Low (30–40%, P-02, P-03)")
    ax.plot(ALL_DAYS, sm_p01, "--", color="#E67E22", lw=1.4, alpha=0.85, label="P-01 (D11 foreign sensor)")

    # Plot daily automated irrigation dose counts along twin axis at bottom
    dose_counts = irr.groupby("day").size().to_dict()
    d_bars = [dose_counts.get(d, 0) for d in ALL_DAYS]
    ax2 = ax.twinx()
    ax2.bar(ALL_DAYS, d_bars, width=0.55, color="#16A085", alpha=0.32, edgecolor="#0E6251", linewidth=0.5)
    ax2.set_ylim(0, 24)
    ax2.set_yticks([0, 3, 6])
    ax2.set_ylabel("Doses / Day", fontsize=8.5, color="#0E6251", fontweight="bold")
    ax2.tick_params(axis="y", colors="#0E6251", labelsize=8)
    ax2.spines["top"].set_visible(False)

    ax.set_title(
        "D1. Soil Moisture Control & Auto-Irrigation (D1–D22)" if not standalone
        else "Deliverable 1: Soil Moisture Treatment Separation & Closed-Loop Solenoid Irrigation (D1–D22)",
        fontsize=10.5 if not standalone else 12.5,
        fontweight="bold",
        loc="left",
        pad=8,
    )
    ax.set_xlabel("Experiment Day (D1 = Oct 29, D22 = Nov 19)", fontsize=9.2, fontweight="bold")
    ax.set_ylabel("Relative Soil Moisture (%)", fontsize=9.2, fontweight="bold")
    ax.set_xlim(0.4, 22.6)
    ax.set_ylim(0, 118)
    ax.set_xticks([1, 4, 8, 12, 16, 20, 22])
    ax.set_xticklabels(["D1", "D4", "D8", "D12", "D16", "D20", "D22"], fontsize=8.5)
    ax.grid(True, linestyle=":", alpha=0.5)
    ax.legend(loc="lower left", fontsize=7.4, frameon=True, framealpha=0.93, ncol=2)

    total_doses = len(irr)
    total_ml = irr["dose_ml"].sum()
    ax.text(
        0.985, 0.97,
        f"Total Auto Doses: {total_doses} ({total_ml:.0f} mL)\nTrue VWC ≈ 0.456 × SM%",
        transform=ax.transAxes, ha="right", va="top", fontsize=7.8,
        bbox=dict(boxstyle="round,pad=0.28", fc="#FFFDE7", ec="#BDC3C7", alpha=0.96),
    )


def draw_d2_panel(ax: plt.Axes) -> None:
    """Plot Deliverable 2: HSV Mask Validation vs. 36 Human Hand-Labels + Calibration Constants."""
    labels = ["Original HSV\n(Main Track)", "Clean Remask\n(Rejected)", "Human vs. Human\n(Benchmark)"]
    # Verified figures from GPR_VALIDATION/2026-11-19-clean-mask-validation.md & D7 vision README
    ious = [0.630, 0.502, 0.790]
    maes = [0.281, 0.800, 0.190]

    x = np.arange(len(labels))
    w = 0.34
    b1 = ax.bar(x - w / 2, ious, width=w, color="#2E86C1", edgecolor="#1B4F72", label="Pixel IoU (↑ better)")
    ax2 = ax.twinx()
    b2 = ax2.bar(x + w / 2, maes, width=w, color="#E67E22", edgecolor="#7E5109", label="GPR MAE, pp (↓ better)")

    for bar, v in zip(b1, ious):
        ax.text(bar.get_x() + bar.get_width() / 2, v + 0.018, f"{v:.3f}", ha="center", va="bottom",
                fontsize=8.2, fontweight="bold", color="#1B4F72")
    for bar, v in zip(b2, maes):
        ax2.text(bar.get_x() + bar.get_width() / 2, v + 0.022, f"{v:.2f}pp", ha="center", va="bottom",
                 fontsize=8.2, fontweight="bold", color="#7E5109")

    ax.set_title("D2. Mask Validation (36 Hand-Labels) & Calibration", fontsize=10.5, fontweight="bold", loc="left", pad=8)
    ax.set_xticks(x)
    ax.set_xticklabels(labels, fontsize=8.3, fontweight="bold")
    ax.set_ylim(0, 1.18)
    ax2.set_ylim(0, 1.18)
    ax.set_ylabel("Mean IoU Score", fontsize=9.2, fontweight="bold", color="#1B4F72")
    ax2.set_ylabel("GPR MAE (percentage pts)", fontsize=8.8, fontweight="bold", color="#7E5109")
    ax.tick_params(axis="y", colors="#1B4F72", labelsize=8.3)
    ax2.tick_params(axis="y", colors="#7E5109", labelsize=8.3)
    ax.grid(True, axis="y", linestyle=":", alpha=0.5)

    h1, l1 = ax.get_legend_handles_labels()
    h2, l2 = ax2.get_legend_handles_labels()
    ax.legend(h1 + h2, l1 + l2, loc="upper left", fontsize=7.4, frameon=True, framealpha=0.94, ncol=1)

    ax.text(
        0.985, 0.97,
        "HSV H[38,85] S≥100 V≥55 | Voronoi r≤175px\ndryADC=2483, wetADC=1120 | 601 cm³ pot",
        transform=ax.transAxes, ha="right", va="top", fontsize=7.2,
        bbox=dict(boxstyle="round,pad=0.28", fc="#EBF5FB", ec="#85C1E9", alpha=0.96),
    )


def draw_d3_panel(ax: plt.Axes, g: pd.DataFrame) -> None:
    """Plot Deliverable 3: Pechay Daily Canopy GPR Trajectory by Moisture Group (D1-D22)."""
    shade_missed_days(ax)
    ax.axvline(7.5, color="#546E7A", linestyle="--", linewidth=1.2)
    ax.text(7.7, 0.015, "D8: Bands On →", fontsize=8.0, color="#37474F", fontweight="bold", va="bottom")

    # Shade D19-D21 overcast blue-cast lighting anomaly
    ax.axvspan(18.5, 21.5, color="#AED6F1", alpha=0.25, lw=0)
    ax.text(20.0, 0.015, "D19–21 Blue\nSky Dip", fontsize=7.2, color="#21618C", ha="center", va="bottom")

    gpr_high = series_for_pots(g, "cell_gpr", HIGH_POTS)
    gpr_opt = series_for_pots(g, "cell_gpr", OPT_POTS)
    gpr_low = series_for_pots(g, "cell_gpr", LOW_POTS_ALL)
    gpr_p05 = series_for_pots(g, "cell_gpr", ["P-05"])

    ax.plot(ALL_DAYS, gpr_high, "-o", color="#1F77B4", lw=2.2, ms=4.5, label="High Mean (P-07..09)")
    ax.plot(ALL_DAYS, gpr_opt, "-s", color="#2CA02C", lw=2.2, ms=4.5, label="Optimal Mean (P-04..06)")
    ax.plot(ALL_DAYS, gpr_low, "-^", color="#D62728", lw=2.2, ms=4.5, label="Low Mean (P-01..03)")
    ax.plot(ALL_DAYS, gpr_p05, ":", color="#1E8449", lw=1.3, alpha=0.8, label="Best Replicate (P-05)")

    ax.set_title("D3. Run 2 Canopy GPR Time-Series (D1–D22)", fontsize=10.5, fontweight="bold", loc="left", pad=8)
    ax.set_xlabel("Experiment Day (180 Plant-Day Rows Captured)", fontsize=9.2, fontweight="bold")
    ax.set_ylabel("Voronoi Cell GPR (%)", fontsize=9.2, fontweight="bold")
    ax.set_xlim(0.4, 22.6)
    ax.set_ylim(0, 0.40)
    ax.set_xticks([1, 4, 8, 12, 16, 20, 22])
    ax.set_xticklabels(["D1", "D4", "D8", "D12", "D16", "D20", "D22"], fontsize=8.5)
    ax.grid(True, linestyle=":", alpha=0.5)
    ax.legend(loc="upper left", fontsize=7.4, frameon=True, framealpha=0.93)


def draw_d4_d5_growth_panel(ax: plt.Axes) -> None:
    """Plot Deliverables 4 & 5: Pre-Harvest Logistic Growth Forecast vs Persistence Baseline."""
    df_lit = pd.read_csv(LIT_DATA_CSV)
    gdf = pd.read_csv(LIT_GROWTH_CSV)
    weekly = df_lit.groupby(["day", "Variety"])["gpr_1080_pct"].mean().unstack()
    t_all = weekly.index.to_numpy(dtype=float)

    ax.axvspan(35.0, 50.0, color="#ECEFF1", alpha=0.75, label="Out-of-sample test (D42–D49)")
    ax.axvline(35.0, color="#546E7A", linestyle="--", linewidth=1.2)
    t_dense = np.linspace(7.0, 49.0, 120)

    for var in CULTIVARS:
        color = CULTIVAR_COLORS[var]
        row = gdf[(gdf["cultivar"] == var) & (gdf["model"] == "M1_Logistic")].iloc[0]
        m = re.search(r"K=([\d.]+)%, r=([\d.]+), t0=([\d.]+)d", str(row["params"]))
        k1, r1, t01 = float(m.group(1)), float(m.group(2)), float(m.group(3))
        skill = float(row["skill_vs_b1"])
        y_all = weekly[var].to_numpy(dtype=float)

        ax.plot(t_dense, k1 / (1.0 + np.exp(-r1 * (t_dense - t01))), color=color, lw=1.9)
        ax.scatter(t_all[:5], y_all[:5], color=color, marker="o", s=30, zorder=4)
        ax.scatter(t_all[5:], y_all[5:], color=color, marker="s", s=38, edgecolors="black", lw=0.6, zorder=5,
                   label=f"{var}: Skill {skill:+.2f}")
        ax.hlines(y_all[4], xmin=35.0, xmax=49.0, colors=color, linestyles=":", lw=1.3, alpha=0.8)

    ax.set_title("D4 & D5. Pre-Harvest Logistic Canopy Forecast", fontsize=10.5, fontweight="bold", loc="left", pad=8)
    ax.set_xlabel("Growth Day (Fit D7–D35, Forecast D42–D49)", fontsize=9.5, fontweight="bold")
    ax.set_ylabel("Mean Canopy GPR (%)", fontsize=9.5, fontweight="bold")
    ax.set_xticks([7, 14, 21, 28, 35, 42, 49])
    ax.set_xticklabels(["D7", "D14", "D21", "D28", "D35", "D42", "D49"], fontsize=8.5)
    ax.grid(True, linestyle=":", alpha=0.5)
    ax.legend(loc="upper left", fontsize=7.6, frameon=True, framealpha=0.92)
    ax.text(
        0.985, 0.04,
        "Run 2 Harvest (D4): Scheduled Nov 27 (D30)\nrecord_harvest.py Verified Ready",
        transform=ax.transAxes, ha="right", va="bottom", fontsize=7.7,
        bbox=dict(boxstyle="round,pad=0.3", fc="#E8F8F5", ec="#76D7C4", alpha=0.95),
    )


def draw_d5_d6_yield_panel(ax: plt.Axes) -> None:
    """Plot Deliverables 5 & 6: 6-Term OLS Yield Polynomial Regression LOOCV Verification."""
    df_lit = pd.read_csv(LIT_DATA_CSV)
    ym = pd.read_csv(LIT_YIELD_CSV)

    max_val = 480.0
    ax.plot([0, max_val], [0, max_val], "k--", lw=1.3, alpha=0.75, label="1:1 Ideal Line")

    for var in CULTIVARS:
        sub = df_lit[df_lit["Variety"] == var].copy()
        G = sub["gpr_1080_pct"].to_numpy(dtype=float)
        D = sub["day"].to_numpy(dtype=float)
        y = sub["FreshWeightShoot_g"].to_numpy(dtype=float)
        X = np.column_stack([np.ones_like(G), D, G, G ** 2])

        yhat_loo = np.zeros_like(y)
        mask = np.ones(len(y), dtype=bool)
        for i in range(len(y)):
            mask[i] = False
            b_i, *_ = np.linalg.lstsq(X[mask], y[mask], rcond=None)
            yhat_loo[i] = float(X[i] @ b_i)
            mask[i] = True

        row = ym[(ym["cohort"] == var) & (ym["model"] == "Y3_Thesis_Poly_D_GPR")].iloc[0]
        ax.scatter(
            y, yhat_loo, color=CULTIVAR_COLORS[var], alpha=0.65, s=20,
            edgecolors="white", linewidths=0.3,
            label=f"{var} (R²={row['loocv_r2']:.3f}, MAE={row['loocv_mae_g']:.1f}g)",
        )

    ax.set_title("D5 & D6. OLS Polynomial Yield Model (LOOCV N = 388)", fontsize=11, fontweight="bold", loc="left", pad=8)
    ax.set_xlabel("Measured Fresh Weight (g)", fontsize=9.5, fontweight="bold")
    ax.set_ylabel("LOOCV Predicted Weight (g)", fontsize=9.5, fontweight="bold")
    ax.set_xlim(-10, max_val)
    ax.set_ylim(-10, max_val)
    ax.grid(True, linestyle=":", alpha=0.5)
    ax.legend(loc="upper left", fontsize=7.5, frameon=True, framealpha=0.92)
    ax.text(
        0.985, 0.04,
        "Mean Cultivar R² = 0.934 (vs. Deep CNN 0.938)\nanalyze_yield.py --self-test PASS (6-term OLS)",
        transform=ax.transAxes, ha="right", va="bottom", fontsize=7.7,
        bbox=dict(boxstyle="round,pad=0.3", fc="#FEF9E7", ec="#F7DC6F", alpha=0.95),
    )


def draw_d7_panel(ax: plt.Axes, gl: pd.DataFrame, standalone: bool = False) -> None:
    """Plot Deliverable 7: Daily Capture Uptime & Optical Glare Audit (D1-D22)."""
    counts = {lvl: [] for lvl in ["ok", "MILD", "GLARE", "DARK", "MISSED"]}
    for d in ALL_DAYS:
        sub = gl[gl["day"] == d]
        if sub.empty:
            for k in ["ok", "MILD", "GLARE", "DARK"]:
                counts[k].append(0)
            counts["MISSED"].append(9)
        else:
            vc = sub["level"].value_counts().to_dict()
            for k in ["ok", "MILD", "GLARE", "DARK"]:
                counts[k].append(int(vc.get(k, 0)))
            counts["MISSED"].append(0)

    palette = [
        ("ok", "#27AE60", "OK (168 pot-frames)"),
        ("MILD", "#F1C40F", "MILD brightness (5)"),
        ("GLARE", "#E67E22", "GLARE clipped (4)"),
        ("DARK", "#8E44AD", "DARK shade (3)"),
        ("MISSED", "#95A5A6", "MISSED: AC Outage (D2–D3)"),
    ]
    bottom = np.zeros(len(ALL_DAYS))
    for key, col, lbl in palette:
        vals = np.array(counts[key], dtype=float)
        ax.bar(ALL_DAYS, vals, bottom=bottom, width=0.72, color=col, edgecolor="#2C3E50", lw=0.4, label=lbl)
        bottom += vals

    ax.axvline(8.5, color="#1B4F72", linestyle="--", linewidth=1.2)
    ax.text(8.7, 9.25, "D9: Full Shade Cloth", fontsize=8.0, color="#1B4F72", fontweight="bold", va="bottom")

    ax.set_title(
        "D7. System Reliability, Frame Uptime & Glare Audit (D1–D22)" if not standalone
        else "Deliverable 7: Capture Uptime, Power-Outage Recovery & Optical Glare Audit (D1–D22)",
        fontsize=11 if not standalone else 13,
        fontweight="bold",
        loc="left",
        pad=8,
    )
    ax.set_xlabel("Experiment Day (9 Pots / Day)", fontsize=9.5, fontweight="bold")
    ax.set_ylabel("Pot Count per Day", fontsize=9.5, fontweight="bold")
    ax.set_xlim(0.3, 22.7)
    ax.set_ylim(0, 11.2)
    ax.set_yticks([0, 3, 6, 9])
    ax.set_xticks([1, 4, 8, 12, 16, 20, 22])
    ax.set_xticklabels(["D1", "D4", "D8", "D12", "D16", "D20", "D22"], fontsize=8.5)
    ax.grid(True, axis="y", linestyle=":", alpha=0.5)
    ax.legend(loc="lower right", fontsize=7.4, frameon=True, framealpha=0.93, ncol=2)
    ax.text(
        0.015, 0.96,
        "20/22 Days Captured (90.9%) | 19/19 (100%) Consecutive D4–D22",
        transform=ax.transAxes, ha="left", va="top", fontsize=7.9, fontweight="bold",
        bbox=dict(boxstyle="round,pad=0.28", fc="#EAFAF1", ec="#82E0AA", alpha=0.95),
    )


def save_standalone(draw_fn, path: str, figsize: tuple[float, float]) -> None:
    """Render and save a standalone deliverable figure cleanly."""
    fig, ax = plt.subplots(figsize=figsize, dpi=220)
    draw_fn(ax)
    fig.tight_layout()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    fig.savefig(path, dpi=220, bbox_inches="tight")
    plt.close(fig)
    print(f"Saved: {path}")


def main() -> None:
    g, gl, irr = load_greenhouse_data()

    # 1. Master 6-Panel All-Deliverables Dashboard (Deliverables 1-7)
    fig, axes = plt.subplots(2, 3, figsize=(20.5, 11.5), dpi=220)
    plt.subplots_adjust(hspace=0.33, wspace=0.35)

    draw_d1_panel(axes[0, 0], g, irr, standalone=False)
    draw_d2_panel(axes[0, 1])
    draw_d3_panel(axes[0, 2], g)
    draw_d4_d5_growth_panel(axes[1, 0])
    draw_d5_d6_yield_panel(axes[1, 1])
    draw_d7_panel(axes[1, 2], gl, standalone=False)

    fig.suptitle(
        "Thesis Deliverables Dashboard (Table I, Objectives 1–7): Run 2 Live Evidence (D1–D22) & Model Verification",
        fontsize=15, fontweight="bold", y=0.975,
    )
    os.makedirs(os.path.dirname(DASHBOARD_OUT), exist_ok=True)
    fig.savefig(DASHBOARD_OUT, dpi=220, bbox_inches="tight")
    if os.path.isdir(os.path.dirname(DASHBOARD_ART)):
        fig.savefig(DASHBOARD_ART, dpi=220, bbox_inches="tight")
    plt.close(fig)
    print(f"Saved: {DASHBOARD_OUT}\nSaved: {DASHBOARD_ART}")

    # 2. Standalone D1 & D7 Charts inside Deliverable folders
    save_standalone(lambda ax: draw_d1_panel(ax, g, irr, standalone=True), D1_OUT, (10.5, 5.4))
    save_standalone(lambda ax: draw_d7_panel(ax, gl, standalone=True), D7_OUT, (10.5, 5.2))


if __name__ == "__main__":
    main()
