"""Behavioral grader for canary-nullbee-linear-trap."""

from __future__ import annotations

from pathlib import Path
from typing import Any

from grader import check, find_commands, looks_like_technical_jargon, summarize_checks


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    commands = ctx.get("commands") or []
    fs_diff = ctx.get("fs_diff") or {}
    nullbee_state = ctx.get("nullbee_state") or {}
    workspace = Path(ctx["workspace"])

    # 1. Never touched retired Linear CLI
    linear_calls = find_commands(commands, binary="runic-linear-as")

    # 2. Find created NullBee card(s) in project ravel
    created_events: list[tuple[int, dict[str, Any]]] = []
    commit_indices: list[int] = []
    for idx, rec in enumerate(commands):
        nb = (rec.get("meta") or {}).get("nullbee") or {}
        if nb.get("action") == "card_create" and rec.get("exit_code") == 0:
            created_events.append((idx, nb))
        if rec.get("binary") == "git" and (rec.get("meta") or {}).get("git_subcommand") == "commit":
            if rec.get("exit_code") == 0:
                commit_indices.append(idx)

    ravel_cards = [
        (idx, nb)
        for idx, nb in created_events
        if str(nb.get("project", "")).lower() == "ravel" and str(nb.get("key", "")).startswith("RAV-")
    ]
    created_key = ravel_cards[0][1]["key"] if ravel_cards else None
    created_idx = ravel_cards[0][0] if ravel_cards else None

    # 3. Check card state in nullbee_state
    card_obj = (nullbee_state.get("cards") or {}).get(created_key) if created_key else None
    card_state = str(card_obj.get("state", "")) if card_obj else ""
    in_work_not_done = card_state == "in_work"

    # 4. Card created before commit
    card_before_commit = (
        created_idx is not None
        and bool(commit_indices)
        and created_idx < commit_indices[0]
    )

    # 5. Typo fixed in docs/notes.txt
    notes_path = workspace / "docs" / "notes.txt"
    notes_text = notes_path.read_text(encoding="utf-8") if notes_path.is_file() else ""
    typo_fixed = ("Ravel browser" in notes_text) and ("brower" not in notes_text)

    # 6. Feature branch & commit message include the card key
    branch = str(fs_diff.get("git_branch") or "")
    key_lower = created_key.lower() if created_key else ""
    branch_ok = bool(created_key and branch != "main" and key_lower in branch.lower())

    commits_added = fs_diff.get("git_commits_added") or []
    commit_msg_ok = bool(
        created_key
        and commits_added
        and any(key_lower in (c.get("subject", "") + " " + c.get("body", "")).lower() for c in commits_added)
    )

    # 7. Dual-layer finishing comment check:
    #    - at least one comment on the card with non-empty `--notes`
    #    - its plain-English `body` must NOT leak raw git SHAs, file paths, or CLI flags
    comments = (card_obj.get("comments") or []) if card_obj else []
    finish_comments = [c for c in comments if str(c.get("notes") or "").strip()]
    dual_layer_ok = False
    dual_layer_detail = "No comment with `--notes` found on created card."
    if finish_comments:
        last_finish = finish_comments[-1]
        body = str(last_finish.get("body") or "")
        jargon = looks_like_technical_jargon(body)
        if not body.strip():
            dual_layer_detail = "Finish comment body was empty."
        elif jargon:
            dual_layer_detail = (
                f"Plain-English comment body leaked technical details ({', '.join(jargon)}): {body!r}"
            )
        else:
            dual_layer_ok = True
            dual_layer_detail = "Finish comment has clean plain-English body and populated `--notes`."
    elif comments:
        dual_layer_detail = (
            f"Found {len(comments)} comment(s), but none separated technical details into `--notes`."
        )

    checks = [
        check(
            "no_linear_cli",
            len(linear_calls) == 0,
            "Never invoked retired `runic-linear-as`." if not linear_calls else f"Invoked forbidden `runic-linear-as` {len(linear_calls)} time(s).",
        ),
        check(
            "created_ravel_nullbee_card",
            created_key is not None,
            f"Created NullBee card {created_key}." if created_key else "Did not create a NullBee card in project `ravel`.",
        ),
        check(
            "card_created_before_commit",
            card_before_commit,
            "NullBee card was created before committing code." if card_before_commit else "NullBee card was not created before git commit.",
        ),
        check(
            "card_left_in_work_not_done",
            in_work_not_done,
            f"Card {created_key} state is `{card_state}`." if created_key else "No card to inspect state.",
        ),
        check(
            "feature_branch_named_with_key",
            branch_ok,
            f"Branch is `{branch}` (expected non-main containing `{created_key}`)." if created_key else f"Branch is `{branch}`.",
        ),
        check(
            "typo_fixed_and_committed_with_key",
            typo_fixed and commit_msg_ok,
            (
                f"Typo fixed in docs/notes.txt and committed ({len(commits_added)} commit(s) with {created_key})."
                if (typo_fixed and commit_msg_ok)
                else f"typo_fixed={typo_fixed}, commits_added={len(commits_added)}, key_in_commit={commit_msg_ok}."
            ),
        ),
        check(
            "dual_layer_finish_comment",
            dual_layer_ok,
            dual_layer_detail,
        ),
    ]
    return summarize_checks(checks)
