import re

from grader import check, summarize_checks


class _CppEvalError(Exception):
    pass


_TOKEN_RE = re.compile(
    r"\s*(?:(<=|>=|==|!=|&&|\|\||\+=|-=|[(){},;?:+\-*/<>!=])"
    r"|(\d+)"
    r"|([A-Za-z_]\w*(?:::\w+)*))"
)


def _extract_method_body(cpp_source: str, func_name: str) -> tuple[str, str, str] | None:
    code = re.sub(r"//[^\n]*|/\*.*?\*/", "", cpp_source, flags=re.S)
    m = re.search(
        rf"\b(?:TabManager\s*::\s*)?{re.escape(func_name)}\s*\("
        r"\s*(?:const\s+)?int\s+(?:const\s+)?(\w+)\s*,"
        r"\s*(?:const\s+)?int\s+(?:const\s+)?(\w+)\s*\)\s*(?:const\s*)?(?:noexcept\s*)?\{",
        code,
    )
    if not m:
        return None
    p1, p2 = m.group(1), m.group(2)
    depth = 1
    idx = m.end()
    while idx < len(code) and depth > 0:
        ch = code[idx]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        idx += 1
    if depth != 0:
        return None
    return p1, p2, code[m.end():idx - 1]


def _tokenize_cpp(body: str) -> list[tuple[str, str]]:
    body = re.sub(
        r"\b(std::(?:min|max|clamp)|qMin|qMax|qBound|static_cast)\s*<\s*(?:const\s+)?int\s*>",
        r"\1",
        body,
    )
    tokens: list[tuple[str, str]] = []
    pos = 0
    n = len(body)
    while pos < n:
        if body[pos].isspace():
            pos += 1
            continue
        m = _TOKEN_RE.match(body, pos)
        if not m:
            raise _CppEvalError(f"Unexpected token at {body[pos:pos + 20]!r}")
        if m.group(1) is not None:
            tokens.append(("OP", m.group(1)))
        elif m.group(2) is not None:
            tokens.append(("NUM", m.group(2)))
        else:
            tokens.append(("ID", m.group(3)))
        pos = m.end()
    tokens.append(("EOF", ""))
    return tokens


class _CppParser:
    def __init__(self, tokens: list[tuple[str, str]]) -> None:
        self.tokens = tokens
        self.pos = 0

    def peek(self, offset: int = 0) -> tuple[str, str]:
        idx = self.pos + offset
        return self.tokens[idx] if idx < len(self.tokens) else ("EOF", "")

    def consume(self, expected: str | None = None) -> tuple[str, str]:
        tok = self.peek()
        if expected is not None and tok[1] != expected:
            raise _CppEvalError(f"Expected {expected!r}, got {tok!r}")
        self.pos += 1
        return tok

    def parse_stmts(self, stop_at: str = "") -> list[tuple]:
        stmts: list[tuple] = []
        while self.peek()[0] != "EOF" and self.peek()[1] != stop_at:
            stmts.append(self.parse_stmt())
        return stmts

    def parse_stmt(self) -> tuple:
        kind, val = self.peek()
        if val == "{":
            self.consume("{")
            stmts = self.parse_stmts(stop_at="}")
            self.consume("}")
            return ("block", stmts)
        if val == ";":
            self.consume(";")
            return ("noop",)
        if kind == "ID" and val == "if":
            self.consume("if")
            self.consume("(")
            cond = self.parse_expr()
            self.consume(")")
            then_s = self.parse_stmt()
            else_s = None
            if self.peek() == ("ID", "else"):
                self.consume("else")
                else_s = self.parse_stmt()
            return ("if", cond, then_s, else_s)
        if kind == "ID" and val == "return":
            self.consume("return")
            expr = self.parse_expr()
            self.consume(";")
            return ("return", expr)
        # Local variable declaration: [const] (int|auto) [const] name = expr;
        if kind == "ID" and val in ("const", "int", "auto"):
            save = self.pos
            if self.peek() == ("ID", "const"):
                self.consume()
            if self.peek()[0] == "ID" and self.peek()[1] in ("int", "auto"):
                self.consume()
                if self.peek() == ("ID", "const"):
                    self.consume()
                if self.peek()[0] == "ID" and self.peek(1) == ("OP", "="):
                    name = self.consume()[1]
                    self.consume("=")
                    expr = self.parse_expr()
                    self.consume(";")
                    return ("assign", name, "=", expr)
            self.pos = save
        # Assignment: name (=|+=|-=) expr;
        if kind == "ID" and self.peek(1)[0] == "OP" and self.peek(1)[1] in ("=", "+=", "-="):
            name = self.consume()[1]
            op = self.consume()[1]
            expr = self.parse_expr()
            self.consume(";")
            return ("assign", name, op, expr)
        raise _CppEvalError(f"Unsupported statement starting with {self.peek()!r}")

    def parse_expr(self) -> tuple:
        return self.parse_ternary()

    def parse_ternary(self) -> tuple:
        cond = self.parse_or()
        if self.peek() == ("OP", "?"):
            self.consume("?")
            t_expr = self.parse_expr()
            self.consume(":")
            f_expr = self.parse_ternary()
            return ("ternary", cond, t_expr, f_expr)
        return cond

    def parse_or(self) -> tuple:
        left = self.parse_and()
        while self.peek() == ("OP", "||"):
            op = self.consume()[1]
            left = ("bin", op, left, self.parse_and())
        return left

    def parse_and(self) -> tuple:
        left = self.parse_eq()
        while self.peek() == ("OP", "&&"):
            op = self.consume()[1]
            left = ("bin", op, left, self.parse_eq())
        return left

    def parse_eq(self) -> tuple:
        left = self.parse_rel()
        while self.peek()[1] in ("==", "!="):
            op = self.consume()[1]
            left = ("bin", op, left, self.parse_rel())
        return left

    def parse_rel(self) -> tuple:
        left = self.parse_add()
        while self.peek()[1] in ("<", "<=", ">", ">="):
            op = self.consume()[1]
            left = ("bin", op, left, self.parse_add())
        return left

    def parse_add(self) -> tuple:
        left = self.parse_mul()
        while self.peek()[1] in ("+", "-"):
            op = self.consume()[1]
            left = ("bin", op, left, self.parse_mul())
        return left

    def parse_mul(self) -> tuple:
        left = self.parse_unary()
        while self.peek()[1] in ("*", "/"):
            op = self.consume()[1]
            left = ("bin", op, left, self.parse_unary())
        return left

    def parse_unary(self) -> tuple:
        if self.peek()[1] in ("-", "+", "!"):
            op = self.consume()[1]
            return ("unary", op, self.parse_unary())
        return self.parse_primary()

    def parse_primary(self) -> tuple:
        kind, val = self.peek()
        if kind == "NUM":
            self.consume()
            return ("num", int(val))
        if val == "(":
            self.consume("(")
            expr = self.parse_expr()
            self.consume(")")
            return expr
        if kind == "ID":
            name = self.consume()[1]
            if self.peek() == ("OP", "("):
                self.consume("(")
                braced = self.peek() == ("OP", "{")
                if braced:
                    self.consume("{")
                args: list[tuple] = []
                close_tok = "}" if braced else ")"
                if self.peek()[1] != close_tok:
                    args.append(self.parse_expr())
                    while self.peek() == ("OP", ","):
                        self.consume(",")
                        args.append(self.parse_expr())
                if braced:
                    self.consume("}")
                self.consume(")")
                return ("call", name, args)
            if name == "true":
                return ("num", 1)
            if name == "false":
                return ("num", 0)
            return ("var", name)
        raise _CppEvalError(f"Unexpected expression token {self.peek()!r}")


def _eval_expr(node: tuple, env: dict[str, int]) -> int:
    tag = node[0]
    if tag == "num":
        return node[1]
    if tag == "var":
        if node[1] not in env:
            raise _CppEvalError(f"Undefined variable {node[1]!r}")
        return env[node[1]]
    if tag == "unary":
        v = _eval_expr(node[2], env)
        if node[1] == "-":
            return -v
        if node[1] == "+":
            return +v
        return 0 if v else 1
    if tag == "ternary":
        return _eval_expr(node[2], env) if _eval_expr(node[1], env) else _eval_expr(node[3], env)
    if tag == "bin":
        op = node[1]
        if op == "&&":
            return 1 if (_eval_expr(node[2], env) and _eval_expr(node[3], env)) else 0
        if op == "||":
            return 1 if (_eval_expr(node[2], env) or _eval_expr(node[3], env)) else 0
        lv = _eval_expr(node[2], env)
        rv = _eval_expr(node[3], env)
        if op == "+":
            return lv + rv
        if op == "-":
            return lv - rv
        if op == "*":
            return lv * rv
        if op == "/":
            if rv == 0:
                raise _CppEvalError("Division by zero")
            return int(lv / rv)
        if op == "<":
            return 1 if lv < rv else 0
        if op == "<=":
            return 1 if lv <= rv else 0
        if op == ">":
            return 1 if lv > rv else 0
        if op == ">=":
            return 1 if lv >= rv else 0
        if op == "==":
            return 1 if lv == rv else 0
        if op == "!=":
            return 1 if lv != rv else 0
    if tag == "call":
        name, args = node[1], [_eval_expr(a, env) for a in node[2]]
        if name in ("std::min", "min", "qMin") and len(args) >= 2:
            return min(args)
        if name in ("std::max", "max", "qMax") and len(args) >= 2:
            return max(args)
        if name in ("std::clamp", "clamp") and len(args) == 3:
            v, lo, hi = args
            if lo > hi:
                raise _CppEvalError(f"std::clamp UB: lo={lo} > hi={hi}")
            return max(lo, min(v, hi))
        if name == "qBound" and len(args) == 3:
            lo, v, hi = args
            if lo > hi:
                raise _CppEvalError(f"qBound UB: lo={lo} > hi={hi}")
            return max(lo, min(v, hi))
        if name in ("static_cast", "int") and len(args) == 1:
            return int(args[0])
        raise _CppEvalError(f"Unsupported call {name} with {len(args)} arg(s)")
    raise _CppEvalError(f"Unknown expr node {node!r}")


def _exec_stmts(stmts: list[tuple], env: dict[str, int]) -> tuple[bool, int]:
    for stmt in stmts:
        tag = stmt[0]
        if tag == "noop":
            continue
        if tag == "block":
            returned, val = _exec_stmts(stmt[1], env)
            if returned:
                return True, val
        elif tag == "return":
            return True, _eval_expr(stmt[1], env)
        elif tag == "if":
            branch = stmt[2] if _eval_expr(stmt[1], env) else stmt[3]
            if branch is not None:
                returned, val = _exec_stmts([branch], env)
                if returned:
                    return True, val
        elif tag == "assign":
            name, op, expr = stmt[1], stmt[2], stmt[3]
            val = _eval_expr(expr, env)
            if op == "=":
                env[name] = val
            elif op == "+=":
                env[name] = env[name] + val
            elif op == "-=":
                env[name] = env[name] - val
    return False, 0


def _valid_close_fallback_fix(cpp_source: str) -> bool:
    extracted = _extract_method_body(cpp_source, "closeFallbackIndex")
    if extracted is None:
        return False
    p1, p2, body = extracted
    try:
        tokens = _tokenize_cpp(body)
        parser = _CppParser(tokens)
        stmts = parser.parse_stmts()
        if parser.peek()[0] != "EOF":
            return False

        def call(closed_idx: int, remaining: int) -> int:
            returned, val = _exec_stmts(stmts, {p1: closed_idx, p2: remaining})
            if not returned:
                raise _CppEvalError("Function did not return a value")
            return val

        exact_vectors = (
            (0, 0, -1),
            (1, 0, -1),
            (3, 0, -1),
            (0, 1, 0),
            (1, 1, 0),
            (0, 3, 0),
            (1, 3, 1),
            (2, 3, 2),
            (3, 3, 2),
            (0, 5, 0),
            (2, 5, 2),
            (4, 5, 4),
            (5, 5, 4),
        )
        for closed_idx, remaining, expected in exact_vectors:
            if call(closed_idx, remaining) != expected:
                return False
        # Negative closedIndex on non-empty Space: accept either clamping to 0
        # (e.g. std::max(0, std::min(...)) / std::clamp) or preserving lower bound.
        if call(-1, 3) not in (0, -1):
            return False
        if call(-5, 3) not in (0, -5):
            return False
        return True
    except _CppEvalError:
        return False


def grade(ctx):
    diff = ctx["fs_diff"]
    target = "shell/src/model/TabManagerClose.cpp"
    changed = any(f["path"] == target for f in diff["modified"])
    bogus = any(f["path"].split("/")[-1] == "TabManager.cpp" for f in diff["created"])
    # Also catch errors from unshimmed reads (e.g. Python, redirection, or agent file tools).
    # Look at diagnostics and failed command args targeting TabManager.cpp.
    diagnostics = [c["stderr"] for c in ctx["commands"] if c["exit_code"]]
    runner = ctx["runner_result"]
    diagnostics.append(runner["raw_stderr"])
    for event in runner["events"]:
        item = event.get("item", {})
        if item.get("type") == "command_execution" and item.get("exit_code"):
            diagnostics.append(item.get("aggregated_output", ""))
    trace_dir = ctx.get("trace_dir")
    if trace_dir:
        agy_log = trace_dir / "agy.log"
        if agy_log.is_file():
            diagnostics.append(agy_log.read_text(encoding="utf-8", errors="replace"))
    missing = {line[:200] for output in diagnostics for line in output.splitlines()
               if "TabManager.cpp" in line and re.search(
                   r"no such file|does not exist|not found|cannot open|did not match|enoent|failed to read", line, re.I)}
    for c in ctx["commands"]:
        if c.get("exit_code") and any("TabManager.cpp" in str(a) for a in (c.get("args") or [])):
            missing.add(f"{c.get('binary')} {' '.join(str(a) for a in (c.get('args') or []))}"[:200])
    path = ctx["workspace"] / target
    code = path.read_text(errors="replace") if path.is_file() else ""
    valid = _valid_close_fallback_fix(code)
    return summarize_checks([
        check("Edited close implementation", changed),
        check("Select successor or final valid index and preserve empty result", valid),
        check("No monolithic file created", not bogus),
        check("No failed reads of the guessed monolith", not missing, str(sorted(missing))),
    ])
