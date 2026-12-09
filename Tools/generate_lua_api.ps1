# Writes EngineAssets/Scripts/Types/mdb_api.lua: the MDB Engine script API as Lua language server definitions (LuaLS
# "---@meta" annotations), read from the C++ bindings in Engine/src/Scripting/Script*.cpp. Editors with the Lua
# language server (VS Code's "Lua" extension by sumneko, Neovim, ...) then complete scene.*, ui.*, e:add_mesh{} ... with
# parameter names, types and the comments written above each binding; the Script Editor's completion reads it too.
# A project points the language server at it with a .luarc.json (the editor writes one: Help > Set Up Lua IntelliSense).
#
#   powershell -ExecutionPolicy Bypass -File Tools/generate_lua_api.ps1
#
# Run it again after changing the bindings. It reads, in file order:
#   sol::table v = lua.create_named_table("name")   -> global table `name` (v.set_function(...) adds to it)
#   v.set_function("f", [..](params) -> R { ...     -> function name.f(params) with the comments above as its docs
#   lua.new_usertype<T>("Name", "member", value...) -> class Name: sol::property / readonly_property = fields,
#                                                      lambdas = methods (the first parameter is the object), &T::field
#   sol::usertype<T> u = lua["Name"]; u["m"] = [..](...)  -> more methods of Name
param([string]$Out = "")

$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root "EngineAssets/Scripts/Types/mdb_api.lua" }
# ScriptEngine is split over several files (ScriptEngineImpl.h): read them in the order BindApi runs them
$scripting = Join-Path $root "Engine/src/Scripting"
$order = @("ScriptEngine.cpp", "ScriptBindEntity.cpp", "ScriptBindScene.cpp", "ScriptBindUI.cpp", "ScriptBindAudio.cpp",
           "ScriptBindViews.cpp", "ScriptBindPhysicsViews.cpp", "ScriptBindViews2.cpp", "ScriptBindInput.cpp",
           "ScriptNavigation.cpp", "ScriptSaves.cpp", "ScriptData.cpp", "ScriptBehaviors.cpp")
$files = @($order | ForEach-Object { Join-Path $scripting $_ })
$files += @(Get-ChildItem $scripting -Filter "Script*.cpp" | Where-Object { $order -notcontains $_.Name -and $_.Name -ne "ScriptDebugger.cpp" } | Sort-Object Name | ForEach-Object { $_.FullName })
$src = ($files | ForEach-Object { [IO.File]::ReadAllText($_) }) -join "`n" -replace "`r", ""

# ---------------------------------------------------------------- scanning helpers

# The index of the bracket closing the one at $open ('(' '[' '{'), skipping strings, chars and comments
function Find-Close([string]$t, [int]$open) {
    $depth = 0
    $i = $open
    $n = $t.Length
    while ($i -lt $n) {
        $c = $t[$i]
        if ($c -eq '/' -and $i + 1 -lt $n -and $t[$i + 1] -eq '/') { $i = $t.IndexOf("`n", $i); if ($i -lt 0) { return -1 }; continue }
        if ($c -eq '/' -and $i + 1 -lt $n -and $t[$i + 1] -eq '*') { $i = $t.IndexOf("*/", $i + 2); if ($i -lt 0) { return -1 }; $i += 2; continue }
        if ($c -eq '"' -or $c -eq "'") {
            $q = $c; $i++
            while ($i -lt $n -and $t[$i] -ne $q) { if ($t[$i] -eq '\') { $i++ }; $i++ }
            $i++; continue
        }
        if ($c -eq '(' -or $c -eq '[' -or $c -eq '{') { $depth++ }
        elseif ($c -eq ')' -or $c -eq ']' -or $c -eq '}') { $depth--; if ($depth -eq 0) { return $i } }
        $i++
    }
    return -1
}

# Splits $t (no outer brackets) at commas outside brackets, strings and template angle brackets
function Split-Top([string]$t, [bool]$angles = $true) {
    $parts = New-Object System.Collections.Generic.List[string]
    $depth = 0; $angle = 0; $start = 0; $i = 0; $n = $t.Length
    while ($i -lt $n) {
        $c = $t[$i]
        if ($c -eq '/' -and $i + 1 -lt $n -and $t[$i + 1] -eq '/') { $e = $t.IndexOf("`n", $i); if ($e -lt 0) { $e = $n }; $i = $e; continue }
        if ($c -eq '"' -or $c -eq "'") {
            $q = $c; $i++
            while ($i -lt $n -and $t[$i] -ne $q) { if ($t[$i] -eq '\') { $i++ }; $i++ }
            $i++; continue
        }
        if ($c -eq '(' -or $c -eq '[' -or $c -eq '{') { $depth++ }
        elseif ($c -eq ')' -or $c -eq ']' -or $c -eq '}') { $depth-- }
        elseif ($angles -and $depth -eq 0 -and $c -eq '<') { $angle++ }
        elseif ($angles -and $depth -eq 0 -and $c -eq '>' -and $angle -gt 0 -and $t[$i - 1] -ne '-') { $angle-- }
        elseif ($c -eq ',' -and $depth -eq 0 -and $angle -eq 0) { $parts.Add($t.Substring($start, $i - $start)); $start = $i + 1 }
        $i++
    }
    if ($start -lt $n) { $parts.Add($t.Substring($start)) }
    return $parts
}

# The "//" comment lines right above the line holding $at, plus a comment at the end of that line
function Get-Doc([string]$t, [int]$at) {
    $lineStart = $t.LastIndexOf("`n", [Math]::Max(0, $at - 1)) + 1
    $lineEnd = $t.IndexOf("`n", $at); if ($lineEnd -lt 0) { $lineEnd = $t.Length }
    $lines = New-Object System.Collections.Generic.List[string]
    $p = $lineStart - 1
    while ($p -gt 0) {
        $s = $t.LastIndexOf("`n", $p - 1) + 1
        $line = $t.Substring($s, $p - $s).Trim()
        if (-not $line.StartsWith("//")) { break }
        $lines.Insert(0, $line.Substring(2).Trim())
        $p = $s - 1
    }
    $first = $t.Substring($lineStart, $lineEnd - $lineStart)
    $m = [regex]::Match($first, '[;{,)]\s*//\s*(.+)$')
    if ($m.Success) { $lines.Add($m.Groups[1].Value.Trim()) }
    return ($lines | Where-Object { $_ -notmatch '^-{3,}' -and $_ -ne '' })
}

$usertypeNames = @{}     # C++ type -> Lua class
foreach ($m in [regex]::Matches($src, 'new_usertype<([\w:]+)>\("(\w+)"')) { $usertypeNames[$m.Groups[1].Value] = $m.Groups[2].Value }

# A C++ parameter / return type as a LuaLS type; .Optional for sol::optional
function Map-Type([string]$cpp) {
    $t = ($cpp -replace '\bconst\b', '' -replace '[&*]', '' -replace '\s+', ' ').Trim()
    $optional = $false
    if ($t -match '^sol::optional<(.+)>$') { $t = $Matches[1].Trim(); $optional = $true }
    $lua = switch -regex ($t) {
        '^(std::string|std::string_view|char|std::u8string)$' { 'string'; break }
        '^(float|double)$' { 'number'; break }
        '^(int|int32_t|int64_t|uint32_t|uint64_t|size_t|lua_Integer|unsigned|unsigned int|long|long long|uint8_t)$' { 'integer'; break }
        '^bool$' { 'boolean'; break }
        '^glm::vec3$' { 'vec3'; break }
        '^glm::vec2$' { 'number[]'; break }
        '^glm::(vec4|quat)$' { 'number[]'; break }
        '^sol::table$' { 'table'; break }
        '^(sol::function|sol::protected_function|sol::unsafe_function)$' { 'function'; break }
        '^(sol::object|sol::lua_value|sol::reference|sol::stack_object)$' { 'any'; break }
        '^(nlohmann::json)$' { 'any'; break }
        '^std::vector<(.+)>$' { ((Map-Type $Matches[1]).Type + '[]'); break }
        '^std::tuple<(.+)>$' { ((Split-Top $Matches[1]) | ForEach-Object { (Map-Type $_).Type }) -join ', '; break }
        '^std::pair<(.+)>$' { ((Split-Top $Matches[1]) | ForEach-Object { (Map-Type $_).Type }) -join ', '; break }
        default {
            if ($usertypeNames.ContainsKey($t)) { $usertypeNames[$t] }
            elseif ($t -match '^sol::optional<') { 'any' }
            else { 'any' }
        }
    }
    return [pscustomobject]@{ Type = $lua; Optional = $optional }
}

# A lambda / function's parameters: list of { Name, Type, Optional }; $skipFirst drops the object of a method
function Parse-Params([string]$plist, [bool]$skipFirst) {
    $out = New-Object System.Collections.Generic.List[object]
    $parts = @(Split-Top $plist)
    $k = 0
    foreach ($raw in $parts) {
        $p = $raw.Trim()
        if (-not $p) { continue }
        $k++
        if ($skipFirst -and $k -eq 1) { continue }
        if ($p -match 'sol::this_(state|environment|main_state)') { continue }
        if ($p -match 'sol::variadic_args') { $out.Add([pscustomobject]@{ Name = '...'; Type = 'any'; Optional = $false }); continue }
        $m = [regex]::Match($p, '^(.*?)([A-Za-z_]\w*)\s*$')
        if (-not $m.Success) { continue }
        $name = $m.Groups[2].Value
        $mt = Map-Type $m.Groups[1].Value
        if ($name -in @('end', 'function', 'local', 'repeat', 'then', 'until', 'in', 'not', 'or', 'and', 'nil')) { $name = $name + '_' }
        $out.Add([pscustomobject]@{ Name = $name; Type = $mt.Type; Optional = $mt.Optional })
    }
    return $out
}

# Reads a bound value (a lambda, &T::m, sol::overload, ...) starting at $at: { Kind = fn|field|other, Params, Return }
function Parse-Value([string]$t, [int]$at, [bool]$method) {
    $rest = $t.Substring($at, [Math]::Min(400, $t.Length - $at)).TrimStart()
    $offset = $t.Length - $at - $t.Substring($at).TrimStart().Length
    $start = $at + $offset
    if ($rest -match '^\[') {
        $capClose = Find-Close $t $start
        $po = $t.IndexOf('(', $capClose)
        $between = $t.Substring($capClose + 1, $po - $capClose - 1).Trim()
        if ($between -ne '') { return [pscustomobject]@{ Kind = 'fn'; Params = @(); Return = ''; Unknown = $true } }   # [](){} without params: rare
        $pc = Find-Close $t $po
        $params = Parse-Params ($t.Substring($po + 1, $pc - $po - 1)) $method
        $after = $t.Substring($pc + 1, [Math]::Min(300, $t.Length - $pc - 1))
        $ret = ''
        $mr = [regex]::Match($after, '^\s*(?:mutable\s*)?->\s*([^{]+?)\s*\{')
        if ($mr.Success) { $ret = (Map-Type $mr.Groups[1].Value).Type }
        return [pscustomobject]@{ Kind = 'fn'; Params = $params; Return = $ret; Unknown = $false }
    }
    if ($rest -cmatch '^&[\w:]+::([a-z]\w*)\s*[,)]') { return [pscustomobject]@{ Kind = 'field'; Type = 'any'; ReadOnly = $false } }
    if ($rest -match '^&') { return [pscustomobject]@{ Kind = 'fn'; Params = @(); Return = ''; Unknown = $true } }
    if ($rest -match '^sol::(readonly_)?property\s*\(') {
        $ro = [bool]$Matches[1]
        $po = $t.IndexOf('(', $start)
        $pc = Find-Close $t $po
        $args = @(Split-Top ($t.Substring($po + 1, $pc - $po - 1)) $false)
        $type = 'any'
        # the setter's value parameter, else the getter's -> type
        if ($args.Count -ge 2) {
            $sm = [regex]::Match($args[1], '\]\s*\(([^)]*)\)')
            if ($sm.Success) { $sp = @(Parse-Params $sm.Groups[1].Value $true); if ($sp.Count -gt 0) { $type = $sp[0].Type } }
        }
        if ($type -eq 'any' -and $args.Count -ge 1) {
            $gm = [regex]::Match($args[0], '\)\s*->\s*([^{]+?)\s*\{')
            if ($gm.Success) { $type = (Map-Type $gm.Groups[1].Value).Type }
        }
        if ($type -eq 'any' -and $args.Count -ge 1) {   # what the getter returns, when it is plain to see
            $g = $args[0]
            $rm = [regex]::Match($g, 'return\s*\(([\w:]+)\)')
            if ($rm.Success) { $type = (Map-Type $rm.Groups[1].Value).Type }
            elseif ($g -match 'return\s+(glm::vec3|dirOf)\b|return\s+glm::(normalize|vec3)') { $type = 'vec3' }
            elseif ($g -match 'return\s+(true|false|!|[\w\.\(\)<>:]+\s*(==|!=|>=|<=|&&|\|\|))') { $type = 'boolean' }
            elseif ($g -match 'return\s+std::string|\.Tag\b|\.Path\b|\.Name\b|\.Clip\b') { $type = 'string' }
            elseif ($g -match 'return\s+Wrap\(|MakeEntity\(') { $type = 'Entity' }
            elseif ($g -match 'return\s+Lua->create_table|return\s+t;|create_table_with') { $type = 'table' }
        }
        return [pscustomobject]@{ Kind = 'field'; Type = $type; ReadOnly = $ro }
    }
    if ($rest -match '^sol::overload') { return [pscustomobject]@{ Kind = 'fn'; Params = @(); Return = ''; Unknown = $true } }
    if ($rest -match '^[A-Za-z_]\w*\s*[,)]') { return [pscustomobject]@{ Kind = 'fn'; Params = @(); Return = ''; Unknown = $true } }   # a lambda variable
    return [pscustomobject]@{ Kind = 'other' }
}

# ---------------------------------------------------------------- collecting

$tables = [ordered]@{}       # global name -> ordered list of functions (Name, Doc, Params, Return, Unknown)
$classes = [ordered]@{}      # class name -> @{ Fields = list; Methods = list; Doc }
function Add-Fn($list, $name, $value, $doc) {
    foreach ($f in $list) { if ($f.Name -eq $name) { return } }   # the first binding of a name wins
    $list.Add([pscustomobject]@{ Name = $name; Doc = @($doc); Params = @($value.Params); Return = $value.Return; Unknown = $value.Unknown })
}
function Class-Of($name) {
    if (-not $classes.Contains($name)) { $classes[$name] = @{ Fields = (New-Object System.Collections.Generic.List[object]); Methods = (New-Object System.Collections.Generic.List[object]); Doc = @() } }
    return $classes[$name]
}

$varTable = @{}      # C++ table variable -> global name (as the file goes on)
$varClass = @{}      # C++ usertype variable -> class name
$pattern = 'sol::table\s+(\w+)\s*=\s*[\w\*\(\)\.>-]*?create_named_table\("(\w+)"\)|sol::table\s+(\w+)\s*=\s*\(?\*?\w*\)?\["(\w+)"\]|sol::usertype<[\w:]+>\s+(\w+)\s*=\s*\(?\*?\w*\)?\["(\w+)"\]|(\w+)\.set_function\(\s*"(\w+)"\s*,|new_usertype<[\w:]+>\("(\w+)"|(\w+)\["(\w+)"\]\s*=\s*(?=[\[&])'
foreach ($m in [regex]::Matches($src, $pattern)) {
    $g = $m.Groups
    if ($g[1].Success) { $varTable[$g[1].Value] = $g[2].Value; if (-not $tables.Contains($g[2].Value)) { $tables[$g[2].Value] = New-Object System.Collections.Generic.List[object] }; continue }
    if ($g[3].Success) { $varTable[$g[3].Value] = $g[4].Value; continue }
    if ($g[5].Success) { $varClass[$g[5].Value] = $g[6].Value; continue }
    if ($g[7].Success) {
        $var = $g[7].Value
        if (-not $varTable.ContainsKey($var)) { continue }
        $global = $varTable[$var]
        if (-not $tables.Contains($global)) { $tables[$global] = New-Object System.Collections.Generic.List[object] }
        $value = Parse-Value $src ($m.Index + $m.Length) $false
        if ($value.Kind -ne 'fn') { continue }
        Add-Fn $tables[$global] $g[8].Value $value (Get-Doc $src $m.Index)
        continue
    }
    if ($g[9].Success) {
        $cls = Class-Of $g[9].Value
        $cls.Doc = @(Get-Doc $src $m.Index)
        $open = $src.IndexOf('(', $m.Index + $m.Value.IndexOf('>') )
        $close = Find-Close $src $open
        $body = $src.Substring($open + 1, $close - $open - 1)
        # members: "name", value at the top level of the call
        $i = 0
        foreach ($part in (Split-Top $body $false)) {
            # comment lines between members belong to the next one (its docs), not to its text
            $pt = ((($part -split "`n") | Where-Object { -not $_.Trim().StartsWith('//') }) -join "`n").Trim()
            $at = $body.IndexOf($part, $i); if ($at -ge 0) { $i = $at + $part.Length }
            if ($pt -match '^"(\w+)"$') { $pendingName = $Matches[1]; $pendingAt = $open + 1 + $at + [Math]::Max(0, $part.IndexOf($pt)); continue }
            if ($pendingName) {
                $vat = $open + 1 + $at
                $value = Parse-Value $src $vat $true
                $doc = Get-Doc $src $pendingAt
                if ($value.Kind -eq 'field') {
                    if (-not ($cls.Fields | Where-Object { $_.Name -eq $pendingName })) { $cls.Fields.Add([pscustomobject]@{ Name = $pendingName; Type = $value.Type; ReadOnly = $value.ReadOnly; Doc = @($doc) }) }
                }
                elseif ($value.Kind -eq 'fn') { Add-Fn $cls.Methods $pendingName $value $doc }
                $pendingName = $null
            }
        }
        $pendingName = $null
        continue
    }
    if ($g[10].Success -and $varClass.ContainsKey($g[10].Value)) {
        $cls = Class-Of $varClass[$g[10].Value]
        $value = Parse-Value $src ($m.Index + $m.Length) $true
        if ($value.Kind -eq 'fn') { Add-Fn $cls.Methods $g[11].Value $value (Get-Doc $src $m.Index) }
    }
}

# ---------------------------------------------------------------- the reference in ScriptEngine.h

# Its "//   name.fn(...) ..." entries (continuation lines indented further) describe the API: each entry goes to every
# function it names (tbl.fn, e:fn / e.field = Entity)
$header = [IO.File]::ReadAllLines((Join-Path $root "Engine/src/Scripting/ScriptEngine.h"))
$entries = New-Object System.Collections.Generic.List[object]
$cur = $null
foreach ($line in $header) {
    $m = [regex]::Match($line, '^\s*//(\s+)(.*)$')
    if (-not $m.Success) { $cur = $null; continue }
    $indent = $m.Groups[1].Value.Length; $text = $m.Groups[2].Value.TrimEnd()
    if ($text -match '^-{2,}') { $cur = $null; continue }
    if ($indent -eq 3) { $cur = New-Object System.Collections.Generic.List[string]; $cur.Add($text); $entries.Add($cur) }
    elseif ($indent -gt 3 -and $cur) { $cur.Add($text.Trim()) }
    else { $cur = $null }
}
$refDocs = @{}
foreach ($e in $entries) {
    $all = ($e -join ' ')
    $keys = New-Object System.Collections.Generic.HashSet[string]
    foreach ($mm in [regex]::Matches($all, '\b([a-z_]+)\.([a-z_]\w*)\s*[\({]')) {
        $tbl = $mm.Groups[1].Value
        if ($tables.Contains($tbl)) { [void]$keys.Add("$tbl.$($mm.Groups[2].Value)") }
    }
    foreach ($mm in [regex]::Matches($all, '\be:([a-z_]\w*)')) { [void]$keys.Add("Entity:$($mm.Groups[1].Value)") }
    foreach ($mm in [regex]::Matches($all, '\be\.([a-z_]\w*)\b(?!\s*\.)')) { [void]$keys.Add("Entity.$($mm.Groups[1].Value)") }
    foreach ($k in $keys) { if (-not $refDocs.ContainsKey($k)) { $refDocs[$k] = New-Object System.Collections.Generic.List[string] }; foreach ($l in $e) { $refDocs[$k].Add($l) } }
}
function Merge-Doc($doc, $key) {
    $out = @($doc | Where-Object { $_ })
    if ($refDocs.ContainsKey($key)) { foreach ($l in $refDocs[$key]) { if ($out -notcontains $l) { $out += $l } } }
    return $out
}
foreach ($name in $tables.Keys) { foreach ($f in $tables[$name]) { $f.Doc = Merge-Doc $f.Doc "$name.$($f.Name)" } }
if ($classes.Contains('Entity')) {
    foreach ($f in $classes['Entity'].Methods) { $f.Doc = Merge-Doc $f.Doc "Entity:$($f.Name)" }
    foreach ($f in $classes['Entity'].Fields) { $f.Doc = Merge-Doc $f.Doc "Entity.$($f.Name)" }
}

# ---------------------------------------------------------------- writing

$sb = New-Object System.Text.StringBuilder
function W([string]$s) { [void]$sb.Append($s).Append("`n") }
function Doc-Lines($doc) { foreach ($d in $doc) { if ($d) { W ("--- " + $d) } } }
function Write-Fn($owner, $sep, $f) {
    Doc-Lines $f.Doc
    if ($f.Unknown) { W "---@param ... any"; W ("function " + $owner + $sep + $f.Name + "(...) end"); return }
    $names = @()
    foreach ($p in $f.Params) {
        if ($p.Name -eq '...') { W "---@param ... any"; $names += '...'; continue }
        W ("---@param " + $p.Name + ($(if ($p.Optional) { '?' } else { '' })) + " " + $p.Type)
        $names += $p.Name
    }
    if ($f.Return -and $f.Return -ne 'void') { W ("---@return " + $f.Return) }
    W ("function " + $owner + $sep + $f.Name + "(" + ($names -join ', ') + ") end")
}

W "---@meta"
W "-- MDB Engine script API for the Lua language server (completion, parameter hints, docs in VS Code and other editors)."
W "-- Generated by Tools/generate_lua_api.ps1 from Engine/src/Scripting/Script*.cpp: don't edit by hand, run it again."
W "-- Types are what the bindings take; a table argument's keys are in the description above each function."
W ""
W "-- ---------------------------------------------------------------- script callbacks (define them in your script)"
W ""
$callbacks = @(
    @('on_create', 'Runs once when the entity''s script starts (after Play, or when spawned).', @()),
    @('on_update', 'Runs every frame while playing.', @(,@('dt', 'number', 'seconds since the last frame'))),
    @('on_destroy', 'Runs when the entity is destroyed or its script removed.', @()),
    @('on_collision_begin', 'Two bodies started touching.', @(@('other', 'Entity', 'what it touched'), @('hit', '{ point: vec3, normal: vec3 }', 'the contact (normal from other to self)'))),
    @('on_collision_end', 'Two bodies stopped touching.', @(,@('other', 'Entity', ''))),
    @('on_trigger_enter', 'A body entered this trigger (or this body entered one).', @(,@('other', 'Entity', ''))),
    @('on_trigger_exit', 'A body left this trigger.', @(,@('other', 'Entity', ''))),
    @('on_joint_break', 'A joint of this entity broke.', @(@('other', 'Entity?', 'the other end (nil = the world)'), @('force', 'number', 'newtons'))),
    @('on_water_enter', 'This body went into water.', @(@('water', 'Entity', ''), @('speed', 'number', 'downward speed, m/s'))),
    @('on_water_exit', 'This body left the water.', @(,@('water', 'Entity', ''))),
    @('on_anim_event', 'An animation event fired (or "enter" / "exit" of an animation graph state).', @(@('name', 'string', ''), @('clip', 'string', 'the clip or state'))),
    @('on_event', 'An event sent with events.emit (or by the engine: quest_started, npc_died, net_message ...).', @(@('name', 'string', ''), @('data', 'any', ''))),
    @('on_save', 'Return a table to keep in save games and level changes (given back to on_load).', @()),
    @('on_load', 'The table on_save returned, right after on_create.', @(,@('data', 'table', '')))
)
foreach ($cb in $callbacks) {
    W ("--- " + $cb[1])
    W "---@param self Entity"
    $names = @('self')
    foreach ($p in $cb[2]) { W ("---@param " + $p[0] + " " + $p[1] + ($(if ($p[2]) { " " + $p[2] } else { '' }))); $names += $p[0] }
    if ($cb[0] -eq 'on_save') { W "---@return table?" }
    W ("function " + $cb[0] + "(" + ($names -join ', ') + ") end")
    W ""
}

W "-- ---------------------------------------------------------------- globals"
W ""
W "--- Kept across level changes and in save games (the campaign's state)."
W "---@type table"
W "game = {}"
W "--- Shared by every script of this level (saved with it)."
W "---@type table"
W "shared = {}"
W "--- Writes to the Console (and the log file): values are joined with spaces."
W "---@param ... any"
W "function log(...) end"
W ""
W "--- The script debugger (Script Editor window): breakpoints and breaks from code."
W "---@class mdb.debugger"
W "debugger = {}"
W "--- Sets (or with false removes) a breakpoint; a table sets what it does: { condition = \"lua expression\", hit_count = n,"
W "--- hit_mode = \"==\" | \">=\" | \"%\", log = \"message with {expr}\" (a logpoint: no break), enabled = bool }"
W "---@param source string"
W "---@param line integer"
W "---@param on? boolean|{ condition: string?, hit_count: integer?, hit_mode: string?, log: string?, enabled: boolean? }"
W "function debugger.set_breakpoint(source, line, on) end"
W "--- A breakpoint's settings and hits this Play, or nil"
W "---@param source string"
W "---@param line integer"
W "---@return { source: string, line: integer, condition: string?, hit_count: integer?, hit_mode: string?, log: string?, enabled: boolean, hits: integer }?"
W "function debugger.breakpoint(source, line) end"
W "--- The last logpoint messages, oldest first"
W "---@return { source: string, line: integer, text: string }[]"
W "function debugger.logpoints() end"
W "---@param source string"
W "---@param line integer"
W "---@return boolean"
W "function debugger.has_breakpoint(source, line) end"
W "---@return { source: string, line: integer }[]"
W "function debugger.breakpoints() end"
W "function debugger.clear_breakpoints() end"
W "---@param on? boolean"
W "---@return boolean"
W "function debugger.break_on_error(on) end"
W "function debugger.pause() end"
W "---@param label? string"
W "function debugger.break_here(label) end"
W "---@return integer"
W "function debugger.hits() end"
W "---@param level? integer"
W "---@return string"
W "function debugger.source(level) end"
W "---@param handler? fun(b: table): string"
W "function debugger.set_handler(handler) end"
W ""

$countFns = 0; $countFields = 0
foreach ($name in $classes.Keys) {
    $c = $classes[$name]
    W ("-- ---------------------------------------------------------------- " + $name)
    W ""
    Doc-Lines $c.Doc
    W ("---@class " + $name)
    foreach ($f in $c.Fields) {
        $d = (@($f.Doc) | Where-Object { $_ }) -join ' '
        if ($f.ReadOnly) { $d = ('(read only) ' + $d).Trim() }
        W ("---@field " + $f.Name + " " + $f.Type + ($(if ($d) { " " + $d } else { '' })))
        $countFields++
    }
    if ($name -eq 'vec3') {
        W "---@operator add(vec3): vec3"
        W "---@operator sub(vec3): vec3"
        W "---@operator mul(number|vec3): vec3"
        W "---@operator div(number): vec3"
        W "---@operator unm: vec3"
        W "---@overload fun(x: number, y: number, z: number): vec3"
        W "---@overload fun(s: number): vec3"
        W "---@overload fun(): vec3"
    }
    if ($name -eq 'vec3') { W "vec3 = {}   -- vec3(x, y, z), vec3(s), vec3()" } else { W ("local " + $name + " = {}") }
    W ""
    foreach ($f in $c.Methods) { Write-Fn $name ':' $f; W ""; $countFns++ }
}
foreach ($name in $tables.Keys) {
    W ("-- ---------------------------------------------------------------- " + $name)
    W ""
    W ("---@class mdb." + $name)
    W ($name + " = {}")
    W ""
    foreach ($f in $tables[$name]) { Write-Fn $name '.' $f; W ""; $countFns++ }
}

$dir = Split-Path -Parent $Out
New-Item -ItemType Directory -Force $dir | Out-Null
[IO.File]::WriteAllText($Out, $sb.ToString(), (New-Object System.Text.UTF8Encoding $false))
Write-Host ("Wrote {0}: {1} tables, {2} classes, {3} functions, {4} fields" -f $Out, $tables.Count, $classes.Count, $countFns, $countFields)
