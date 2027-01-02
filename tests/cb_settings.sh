#!/usr/bin/env bash
# Changes settings of devices on circuit networks which carry constant signals.
# FA_CB_SKIP does not visit such devices, so it has to notice every change.
# Each change must take effect in the same tick as in unmodified Factorio.
set -euo pipefail
prlimit --pid $$ --core=1:1 # quieter than 0, which still starts systemd-coredump
root=$(realpath "${1:?pass the Linux 2.1.28 installation directory}")
lib=$(realpath "${2:-$(dirname "$0")/../libfactorio_alloc.so}")
[[ -x "$root/bin/x64/factorio" && -d "$root/data/base" && -f "$lib" ]]
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/scenarios/settings" "$tmp/mods"
cat >"$tmp/config.ini" <<EOF_CONFIG
[path]
read-data=$root/data
write-data=$tmp
EOF_CONFIG
cat >"$tmp/mods/mod-list.json" <<'EOF_MODS'
{"mods":[{"name":"base","enabled":true},{"name":"elevated-rails","enabled":false},
{"name":"quality","enabled":false},{"name":"recycler","enabled":false},
{"name":"space-age","enabled":false}]}
EOF_MODS
cat >"$tmp/scenarios/settings/control.lua" <<'EOF_LUA'
local W = defines.wire_connector_id
local iron = {type="item", name="iron-plate", quality="normal"}

local A = {type="virtual", name="signal-A", quality="normal"}
local B = {type="virtual", name="signal-B", quality="normal"}
local FIRST, STEP = 120, 30


local function text(signals)
  local t = {}
  for _, s in pairs(signals or {}) do t[#t+1] = s.signal.name .. "=" .. s.count end
  table.sort(t)
  return table.concat(t, ",")
end
local function out(e) return text(e.get_signals(W.combinator_output_red)) end
local function net(e) return text(e.get_signals(W.circuit_red)) end
local function cb(e) return e.get_or_create_control_behavior() end
-- The entity which took the place of another one
local function now(e) return e.valid and e or storage.replaced end
local function enabled(e) e = now(e) return e.name .. " " .. tostring(cb(e).disabled) end
local function only_if(comparator) return function(e)
  cb(e).circuit_enable_disable = true
  cb(e).circuit_condition = {first_signal=iron, comparator=comparator, constant=0} end end
local function upgrade(target) return function(e)
  assert(e.order_upgrade{target=target, force=e.force})
  storage.replaced = assert(e.apply_upgrade()) end end


-- name, prototype, settings before, change, what to look at
local cases = {
  {"filler change", "decider-combinator", nil, function() end, out},
  {"decider parameters", "decider-combinator", nil, function(e)
    cb(e).parameters = {conditions={{first_signal=iron, comparator=">", constant=0}},
      outputs={{signal=B, copy_count_from_input=false}}} end, out},
  {"decider condition", "decider-combinator", nil, function(e)
    cb(e).set_condition(1, {first_signal=iron, comparator="<", constant=0}) end, out},
  {"decider output", "decider-combinator", nil, function(e)
    cb(e).set_output(1, {signal=B, copy_count_from_input=false}) end, out},
  {"arithmetic parameters", "arithmetic-combinator", function(e)
    cb(e).parameters = {first_signal=iron, second_constant=2, operation="*", output_signal=A} end, function(e)
    cb(e).parameters = {first_signal=iron, second_constant=5, operation="+", output_signal=B} end, out},
  {"decider input wires", "decider-combinator", nil, function(e)
    cb(e).parameters = {conditions={{first_signal=iron, comparator=">", constant=0,
      first_signal_networks={red=false, green=true}}}, outputs={{signal=A}}} end, out},
  {"decider deconstruction", "decider-combinator", nil, function(e) e.order_deconstruction(e.force) end, out},
  {"decider deconstruction cancelled", "decider-combinator", function(e) e.order_deconstruction(e.force) end,
    function(e) e.cancel_deconstruction(e.force) end, out},
  {"lamp condition", "small-lamp", function(e)
    cb(e).circuit_enable_disable = true
    cb(e).circuit_condition = {first_signal=iron, comparator=">", constant=0} end, function(e)
    cb(e).circuit_condition = {first_signal=iron, comparator="<", constant=0} end,
    function(e) return tostring(cb(e).disabled) end},
  {"lamp colors", "small-lamp", function(e) cb(e).use_colors = false end, function(e)
    cb(e).use_colors = true
    cb(e).color_mode = defines.control_behavior.lamp.color_mode.components
    cb(e).red_signal = iron end, function(e) return serpent.line(cb(e).color) end},
  {"lamp color signal", "small-lamp", function(e)
    cb(e).use_colors = true
    cb(e).color_mode = defines.control_behavior.lamp.color_mode.components
    cb(e).red_signal = iron end, function(e) cb(e).green_signal = iron end,
    function(e) return serpent.line(cb(e).color) end},
  {"lamp input wires", "small-lamp", function(e)
    cb(e).circuit_enable_disable = true
    cb(e).circuit_condition = {first_signal=iron, comparator=">", constant=0} end, function(e)
    cb(e).input_networks = {red=false, green=true} end,
    function(e) return tostring(cb(e).disabled) end},
  {"display panel", "display-panel", function(e)
    cb(e).records = {{text="old", condition={first_signal=iron, comparator=">", constant=0}}} end, function(e)
    cb(e).records = {{text="new", condition={first_signal=iron, comparator=">", constant=0}}} end,
    function(e) return tostring(e.display_panel_text) end},
  {"belt read", "transport-belt", function(e)
    cb(e).read_contents = false
    e.get_transport_line(1).insert_at_back{name="copper-plate", count=1} end, function(e) cb(e).read_contents = true end, net},
  {"assembler read working", "assembling-machine-2", function(e)
    e.set_recipe("iron-gear-wheel") e.insert{name="iron-plate", count=100} end, function(e)
    cb(e).circuit_read_working = true
    cb(e).circuit_working_signal = B end, net},
  {"assembler set recipe", "assembling-machine-2", nil, function(e) cb(e).circuit_set_recipe = true end,
    function(e) local r = e.get_recipe() return r and r.name or "none" end, "iron-gear-wheel"},
  {"assembler read contents", "assembling-machine-2", function(e)
    e.set_recipe("iron-gear-wheel") e.insert{name="iron-plate", count=1} end,
    function(e) cb(e).circuit_read_contents = true end, net},
  {"furnace read fuel", "stone-furnace", function(e) e.insert{name="coal", count=3} end, function(e)
    cb(e).read_fuel = true end, net},
  {"inserter condition", "inserter", function(e)
    cb(e).circuit_enable_disable = true
    cb(e).circuit_condition = {first_signal=iron, comparator=">", constant=0} end, function(e)
    cb(e).circuit_condition = {first_signal=iron, comparator="<", constant=0} end,
    function(e) return tostring(cb(e).disabled) end},
  {"inserter input wires", "inserter", function(e)
    cb(e).circuit_enable_disable = true
    cb(e).circuit_condition = {first_signal=iron, comparator=">", constant=0} end, function(e)
    cb(e).input_networks = {red=false, green=true} end,
    function(e) return tostring(cb(e).disabled) end},
  {"drill read resources", "burner-mining-drill", nil, function(e)
    cb(e).circuit_read_resources = false end, net},
  {"furnace read ingredients", "stone-furnace", function(e) e.insert{name="iron-ore", count=4} end, function(e)
    cb(e).circuit_read_ingredients = true end, net},
  {"assembler read ingredients", "assembling-machine-2", function(e)
    e.set_recipe("iron-gear-wheel") end, function(e) cb(e).circuit_read_ingredients = true end, net},
  {"requester condition", "requester-chest", function(e)
    cb(e).circuit_condition_enabled = true
    cb(e).circuit_condition = {first_signal=iron, comparator=">", constant=0} end, function(e)
    cb(e).circuit_condition = {first_signal=iron, comparator="<", constant=0} end,
    function(e) return tostring(e.status) end},
  {"requester set requests", "requester-chest", nil, function(e) cb(e).set_requests = true end,
    function(e) local p = e.get_requester_point() return tostring(p and p.filters and #p.filters) end},
  {"decider else output", "decider-combinator", function(e)
    cb(e).set_condition(1, {first_signal=iron, comparator="<", constant=0}) end, function(e)
    cb(e).add_else_output({signal=B, copy_count_from_input=false}) end, out},
  {"decider copy settings", "decider-combinator", nil, function(e)
    cb(storage.other).parameters = {conditions={{first_signal=iron, comparator=">", constant=0}},
      outputs={{signal=B, copy_count_from_input=false}}}
    e.copy_settings(storage.other) end, out},
  {"decider wire", "decider-combinator", nil, function(e)
    e.get_wire_connector(W.combinator_input_red, true).disconnect_all() end, out},
  {"decider rotation", "decider-combinator", nil, function(e) e.rotate() end, out},
  {"decider inactive", "decider-combinator", nil, function(e) e.disabled_by_script = true
    cb(e).set_output(1, {signal=B, copy_count_from_input=false}) end, out},
  {"decider blueprint over it", "decider-combinator", nil, function(e)
    local i = game.create_inventory(1)
    i.insert{name="blueprint"}
    local p = cb(e).parameters
    p.outputs[1].signal = B
    i[1].set_blueprint_entities{{entity_number=1, name=e.name, position={0.5,1}, direction=e.direction,
      control_behavior={decider_conditions={conditions=p.conditions, outputs=p.outputs}}}}
    i[1].build_blueprint{surface=e.surface, force=e.force, position=e.position}
    i.destroy() end, out},
  {"decider loses a neighbor", "decider-combinator", nil, function(e) storage.source[e.unit_number].destroy() end, out},
  {"display panel text", "display-panel", function(e)
    cb(e).records = {{text="old", condition={first_signal=iron, comparator=">", constant=0}}} end, function(e)
    e.display_panel_text = "script" end, function(e) return tostring(e.display_panel_text) end},
  {"inserter upgraded, enabled", "inserter", only_if(">"), upgrade("fast-inserter"), enabled},
  {"inserter upgraded, disabled", "inserter", only_if("<"), upgrade("fast-inserter"), enabled},
  {"inserter fast replaced", "inserter", only_if("<"), function(e)
    storage.replaced = assert(e.surface.create_entity{name="fast-inserter", position=e.position,
      direction=e.direction, force=e.force, fast_replace=true, spill=false}) end, enabled},
  {"belt upgraded", "transport-belt", function(e)
    cb(e).read_contents = true
    e.get_transport_line(1).insert_at_back{name="copper-plate", count=1} end, upgrade("fast-transport-belt"),
    function(e) return now(e).name .. " " .. net(now(e)) end},
  {"assembler upgraded", "assembling-machine-2", function(e) cb(e).circuit_set_recipe = true end, upgrade("assembling-machine-3"),
    function(e) local r = now(e).get_recipe() return now(e).name .. " " .. (r and r.name or "none") end, "iron-gear-wheel"},
  {"source", "constant-combinator", function(e) cb(e).get_section(1).set_slot(1, {value={type="item", name="iron-plate", quality="normal", comparator="="}, min=3}) end, function(e)
    cb(e).get_section(1).set_slot(1, {value={type="item", name="iron-plate", quality="normal", comparator="="}, min=77}) end, net},
}

script.on_init(function()
  local s, f = game.surfaces[1], game.forces.player
  s.request_to_generate_chunks({0,0}, 5)
  s.force_generate_chunk_requests()
  for _, e in pairs(s.find_entities()) do if e.type ~= "character" then e.destroy() end end
  local tiles = {}
  for x = -140, 139 do for y = -40, 39 do tiles[#tiles+1] = {name="concrete", position={x,y}} end end
  s.set_tiles(tiles)
  local function put(name, x, y)
    return assert(s.create_entity{name=name, position={x,y}, force=f, direction=defines.direction.north}, name)
  end
  for x = -130, 130, 16 do put("substation", x, 0) end
  local ei = put("electric-energy-interface", -130, 6)
  ei.power_production = 1e9
  ei.electric_buffer_size = 1e10
  local function wire(a, ca, b, cb_) assert(a.get_wire_connector(ca, true).connect_to(b.get_wire_connector(cb_, true))) end
  storage.source = {}
  local function source(x, y, name)
    local c = put("constant-combinator", x, y)
    cb(c).get_section(1).set_slot(1, {value={type="item", name=name or "iron-plate", quality="normal", comparator="="}, min=5})
    return c
  end
  local function decider(e)
    cb(e).parameters = {conditions={{first_signal=iron, comparator=">", constant=0}},
      outputs={{signal=A, copy_count_from_input=false}}}
  end
  for i = 1, 90 do
    local e = put("decider-combinator", -118 + 2 * i, 4)
    decider(e)
    wire(source(-118 + 2 * i, 7), W.circuit_red, e, W.combinator_input_red)
  end
  storage.dev = {}
  storage.other = put("decider-combinator", 126, 4)
  for i, c in ipairs(cases) do
    local x = -130 + 6 * i
    if c[2] == "burner-mining-drill" then
      s.create_entity{name="iron-ore", position={x,-6}, amount=5000}
    end
    local e = put(c[2], x, -6)
    if c[2] == "decider-combinator" then decider(e) end
    if c[3] then c[3](e) end
    if c[2] ~= "constant-combinator" then
      cb(e)
      local comb = e.type == "decider-combinator" or e.type == "arithmetic-combinator"
      storage.source[e.unit_number] = source(x, -11, c[6])
      wire(storage.source[e.unit_number], W.circuit_red, e, comb and W.combinator_input_red or W.circuit_red)
      -- Without a second device on it, the output has no network to read
      if comb then wire(e, W.combinator_output_red, put("small-lamp", x + 2, -6), W.circuit_red) end
    else
      wire(e, W.circuit_red, put("small-lamp", x + 2, -6), W.circuit_red)
    end
    storage.dev[i] = e
  end
end)

script.on_event(defines.events.on_tick, function(ev)
  local t = ev.tick - FIRST
  if t < -2 then return end
  local i = math.floor((t + 2) / STEP) + 1
  local c, e = cases[i], storage.dev[i]
  if not c then script.finish_test(true) return end
  local k = (t + 2) % STEP - 2
  if k <= 12 then log("CBSET " .. c[1] .. " | " .. k .. " | " .. c[5](e)) end
  if k == 0 then c[4](e) end
end)
EOF_LUA
ticks=2400
fail=0
for mode in vanilla ${MODES:-preset noprep alone relaxed shadow}; do
    opts=("LD_PRELOAD=$lib" FA_STATS=2 FA_ALL_OPT=1)
    case "$mode" in
        vanilla) opts=() ;;
        preset) ;;
        noprep) opts+=(FA_CB_PREP=0) ;;
        alone) opts=("LD_PRELOAD=$lib" FA_STATS=2 FA_ALL_OPT=0 FA_CB_OPT=1 FA_CB_SKIP=3) ;;
        relaxed) opts+=(FA_CB_SKIP=1) ;;
        shadow) opts+=(FA_CB_SKIP=2) ;;
    esac
    log="$tmp/run-$mode.log"
    if ! timeout 120 env -i HOME="$tmp" PATH="$PATH" FA_POOL_GB=-1 "${opts[@]}" \
        "$root/bin/x64/factorio" --config "$tmp/config.ini" --mod-directory "$tmp/mods" \
        --test-scenario settings --map-gen-seed 1234 --test-ticks $ticks >"$log" 2>&1 ||
        ! grep -q 'Test passed at tick' "$log"; then
        grep -A8 'Error' "$log" | head -20 >&2
        tail -3 "$log" >&2
        exit 1
    fi
    sed -n 's/^.*CBSET //p' "$log" >"$tmp/events-$mode"
    [[ -n ${KEEP:-} ]] && cp "$log" "$KEEP/cb_settings-$mode.log"
    [[ $mode == vanilla ]] && continue
    # Equal because nothing was skipped would prove nothing
    if grep -q 'FA_CB_SKIP is off' "$log" || ! grep -qE '\[FA CB SKIP\] ticks=[1-9].* (skip=([1-9]|0\.[1-9])|shadow=[1-9])' "$log"; then
        echo "FAIL cb_settings $mode, FA_CB_SKIP did not skip anything:"
        grep -aE 'FA WARNING|\[FA CB SKIP\] ticks' "$log" | tail -2 | cut -c1-300
        fail=1
    fi
    if ! cmp -s "$tmp/events-vanilla" "$tmp/events-$mode"; then
        fail=1
        echo "FAIL cb_settings $mode, changes which took effect late or not at all:"
        { diff "$tmp/events-vanilla" "$tmp/events-$mode" || true; } | sed -n 's/^> \([^|]*\) | .*/  \1/p' | sort -u
    fi
done
# A change nobody can see would prove nothing
awk -F' \\| ' '{ if (!($1 in first)) first[$1] = $3; if ($3 != first[$1]) seen[$1] = 1 }
    END { for (c in first) if (!(c in seen) && c !~ /^(filler change|decider deconstruction|display panel text|decider deconstruction cancelled|decider rotation|decider inactive)$/) { print "FAIL cb_settings, no visible effect in unmodified Factorio: " c; bad = 1 } exit bad }' "$tmp/events-vanilla" || fail=1
(( fail == 0 )) && echo "PASS cb_settings, $(wc -l <"$tmp/events-vanilla") observations matched unmodified Factorio"
exit $fail
