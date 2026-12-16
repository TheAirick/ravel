-- Ravel launcher recipe (walker). Installed by: ravel launchers connect walker
--
-- A Walker menu (Elephant's Lua menu provider, ~/.config/elephant/menus/ravel.lua) that lists
-- Ravel's tabs, Spaces and actions and switches to the one you pick. Open it with:
--   walker --provider menus:ravel
-- Titles and addresses only; Sandboxed Spaces never show up. RAVEL_BIN: the ravel command.
Name = "ravel"
NamePretty = "Ravel"
Icon = "ravel"
Description = "Search and switch Ravel tabs, Spaces and actions"
Cache = false
SearchName = true
Action = "lua:RavelOpen"

local function quote(text)
  return "'" .. string.gsub(text, "'", "'\\''") .. "'"
end

local function ravel()
  local bin = os.getenv("RAVEL_BIN")
  if bin == nil or bin == "" then
    return "ravel"
  end
  return quote(bin)
end

local MESSAGES = {
  ["3"] = "Ravel isn't running. Open Ravel, then search again.",
  ["4"] = 'Launcher search is off in Ravel. Turn on Settings > General > Command Palette > "Let your desktop launcher search Ravel".',
  ["5"] = "Ravel didn't answer. It may be busy; try again in a moment.",
  ["127"] = "The ravel command wasn't found. Install Ravel or set RAVEL_BIN.",
}

local function message(text)
  return { { Text = text, Subtext = "Ravel", Value = "" } }
end

-- Elephant calls this for every query (Cache = false) and then fuzzy-matches the entries itself,
-- so Ravel searches all tabs, not only the 200 most recent ones.
function GetEntries(query)
  local q = ""
  if type(query) == "string" and query ~= "" then
    q = " --query " .. quote(query)
  end
  local handle = io.popen(ravel() .. " --json palette list --limit 200" .. q .. " 2>/dev/null; echo \"__RAVEL_RC=$?\"")
  if handle == nil then
    return message("Ravel couldn't list tabs.")
  end
  local out = handle:read("*a") or ""
  handle:close()
  local rc = string.match(out, "__RAVEL_RC=(%d+)%s*$") or "1"
  if rc ~= "0" then
    return message(MESSAGES[rc] or "Ravel couldn't list tabs.")
  end
  local payload = jsonDecode((string.gsub(out, "__RAVEL_RC=%d+%s*$", "")))
  local entries = {}
  if type(payload) ~= "table" or type(payload.items) ~= "table" then
    return message("Ravel couldn't list tabs.")
  end
  for _, item in ipairs(payload.items) do
    local sub = item.subtitle or ""
    if item.workspace ~= nil and item.workspace ~= "" and item.kind == "tab" then
      sub = (sub ~= "" and (sub .. " · ") or "") .. item.workspace
    end
    table.insert(entries, {
      Text = item.title or "",
      Subtext = sub,
      Value = item.id or "",
      Icon = (item.kind == "space" and "folder") or (item.kind == "action" and "system-run") or "ravel",
    })
  end
  return entries
end

-- Called with the chosen entry's Value (a palette id such as tab:3). Only well-formed ids are
-- passed on, quoted, so nothing in a title or id can run as a shell command.
function RavelOpen(value)
  if value == nil or not string.match(value, "^[%w_%-]+:[%w_%.%-]+$") then
    return
  end
  os.execute(ravel() .. " palette exec -- '" .. value .. "' >/dev/null 2>&1")
end
