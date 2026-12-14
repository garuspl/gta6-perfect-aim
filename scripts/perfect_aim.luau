-- Perfect Aim: removes the player's bullet spread and turns the game's crosshair
-- into a plain dot.
--
-- How it works (GTA VI 1.0.2.1), all done by plugins/PerfectAim.asi (source:
-- https://github.com/garuspl/gta6-perfect-aim), switched by events from this script:
--   * "perfect_aim:enabled": hooks the game's accuracy roll so every player shot
--     rolls perfect accuracy (NPCs are unchanged), and skips the extra miss chance
--     right after you start moving.
--   * "perfect_aim:force_reticle": forces the game reticle's type. The 3-line
--     crosshair is one type; any other type (0..9 tried) draws a plain dot. The
--     reticle style only changes colours, so it is left to the game.
--   * Not used: PLAYER::_SET_PLAYER_SHOT_INACCURACY_MODIFIER. Its value is read by
--     per-frame aiming code, not by the shot code; values below ~1 made ADS start
--     and stop over and over.
--
-- Controls (saved between sessions; saving this file reloads it in game):
--   F11       : toggle perfect aim
--   Ctrl+F11  : toggle the dot crosshair
--   Alt+F11   : show/hide the small status badge

local DOT_TYPE = 0 -- reticle type forced for the dot

local function load_bool(key: string, fallback: boolean): boolean
    local v = vise.storage.get(key)
    return if type(v) == "boolean" then v else fallback
end

local enabled = load_bool("enabled", true)
local dot = load_bool("dot_reticle", true)
local show_badge = load_bool("show_hud", true)
vise.storage.remove("dot_enabled") -- left over from the old overlay dot mode

-- Tell plugins/PerfectAim.asi what to do.
local function send_state()
    vise.events.emit("perfect_aim:enabled", { on = enabled })
    vise.events.emit("perfect_aim:force_reticle", { style = -1, type = if dot then DOT_TYPE else -1 })
end

-- The plugin announces itself when it loads (also after a plugin hot reload).
vise.events.on("perfect_aim_plugin:ready", function()
    send_state()
end)

vise.log(string.format(
    "perfect_aim: loaded (perfect aim %s, dot %s)",
    if enabled then "on" else "off",
    if dot then "on" else "off"
))

local sent_initial_state = false

vise.on_tick(function(_dt: number)
    if not sent_initial_state then
        sent_initial_state = true
        send_state()
    end

    if not vise.input.just_pressed("F11") or vise.input.is_down("SHIFT") then
        return
    end
    if vise.input.is_down("CTRL") then
        dot = not dot
        vise.storage.set("dot_reticle", dot)
        send_state()
        vise.log("perfect_aim: dot crosshair " .. (if dot then "on" else "off"))
    elseif vise.input.is_down("ALT") then
        show_badge = not show_badge
        vise.storage.set("show_hud", show_badge)
    else
        enabled = not enabled
        vise.storage.set("enabled", enabled)
        send_state()
        vise.log("perfect_aim: " .. (if enabled then "on" else "off"))
    end
end)

vise.on_unload(function(reason: string)
    if reason == "removed" then
        -- the script is gone: give the game its normal accuracy and crosshair back
        vise.events.emit("perfect_aim:enabled", { on = false })
        vise.events.emit("perfect_aim:force_reticle", { style = -1, type = -1 })
    end
end)

vise.ui.on_hud(function()
    if not show_badge or not (enabled or dot) then
        return
    end
    local parts = {}
    if enabled then
        table.insert(parts, "PERFECT AIM")
    end
    if dot then
        table.insert(parts, "DOT")
    end
    local x, y, w, h = 24, 280, 210, 30
    vise.ui.draw_rect(x, y, w, h, 0.05, 0.07, 0.06, 0.80, 6.0)
    vise.ui.draw_rect(x, y, 4, h, 0.30, 0.95, 0.45, 0.95, 2.0)
    vise.ui.draw_text(x + 14, y + 7, table.concat(parts, " + "), 0.75, 1.0, 0.80, 1.0)
end)
