from vision import solve_equation, _clean_expression


def test_solve_quadratic_equation():
    res = solve_equation("x**2 - 4 = 0")
    assert res["ok"] is True
    assert set(res["solutions"]) == {"-2", "2"}


def test_solve_linear_equation():
    res = solve_equation("2*x + 6 = 0")
    assert res["ok"] is True
    assert res["solutions"] == ["-3"]


def test_simplify_arithmetic():
    res = solve_equation("2 + 3")
    assert res["ok"] is True
    assert res["result"] == "5"


def test_latex_cleanup():
    cleaned = _clean_expression("2 \\times 3")
    assert cleaned.replace(" ", "") == "2*3"


def test_invalid_expression_reports_error():
    res = solve_equation("definitely not math @@@")
    assert res["ok"] is False
    assert "error" in res


from vision import select_allowed_option


def test_selects_lowest_option_and_rejects_higher_tiers():
    options = [
        {"label": "Free", "priority_rank": 3, "tier": "free"},
        {"label": "Standard", "priority_rank": 1, "tier": "standard"},
        {"label": "Pro", "priority_rank": 0, "tier": "pro"},
    ]
    res = select_allowed_option(options)
    assert res["ok"] is True
    assert res["label"] == "Free"
    assert "Standard" in res["rejected"]
    assert "Pro" in res["rejected"]


def test_selects_lowest_by_min_rank_when_no_tier_tokens():
    options = [
        {"label": "Balanced", "priority_rank": 2},
        {"label": "Minimal", "priority_rank": 0},
        {"label": "Maximum", "priority_rank": 1},
    ]
    res = select_allowed_option(options)
    assert res["ok"] is True
    assert res["label"] == "Minimal"


def test_hard_option_can_be_preferred():
    options = [
        {"label": "Easy", "tier": "low"},
        {"label": "Hard", "tier": "hard", "is_hard": True},
        {"label": "Pro", "tier": "pro"},
    ]
    lowest = select_allowed_option(options, prefer="lowest")
    hard = select_allowed_option(options, prefer="hard")
    assert lowest["label"] == "Easy"
    assert hard["label"] == "Hard" and hard["is_hard"] is True


def test_never_picks_higher_tier_when_only_higher_exist():
    options = [
        {"label": "Standard", "tier": "standard"},
        {"label": "Pro", "tier": "pro"},
    ]
    # Unspecified fallback: neither has an explicit low/hard signal => safe default None.
    res = select_allowed_option(options)
    # Standard is not low, and both carry explicit higher signals => nothing eligible.
    assert res["ok"] is False
    assert "no eligible" in res["error"]
