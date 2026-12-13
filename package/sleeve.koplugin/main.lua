-- Sleeve for KOReader: open the player, and control the music without
-- leaving your book (Tools → Sleeve, or bind the actions to gestures).
--
-- KOReader grabs its input devices exclusively (EVIOCGRAB), so Sleeve would
-- get no touches while KOReader is merely paused. Opening Sleeve lets go of
-- them, runs Sleeve in the foreground (KOReader waits), then takes them back
-- and repaints.
local Device = require("device")
local Dispatcher = require("dispatcher")
local InfoMessage = require("ui/widget/infomessage")
local Notification = require("ui/widget/notification")
local UIManager = require("ui/uimanager")
local WidgetContainer = require("ui/widget/container/widgetcontainer")
local logger = require("logger")
local _ = require("gettext")
local T = require("ffi/util").template

local DIR = "/mnt/us/extensions/sleeve"
local LAUNCHER = DIR .. "/launch.sh"
local BIN = DIR .. "/bin/sleeve"
local HERE = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"

local Sleeve = WidgetContainer:extend{
    name = "sleeve",
    is_doc_only = false,
}

-- One command to the player; returns its reply line.
local function ctl(cmd)
    local f = io.popen(BIN .. " ctl " .. cmd .. " 2>/dev/null")
    if not f then return "" end
    local out = f:read("*l") or ""
    f:close()
    return out
end

local function status()
    local s = {}
    local line = ctl("STATUS")
    if line:sub(1, 2) ~= "OK" then return nil end
    for k, v in line:gmatch("\t([%w]+)=([^\t]*)") do s[k] = v end
    s.st = tonumber(s.st) or 0
    s.vol = tonumber(s.vol) or 0
    s.sleep = tonumber(s.sleep) or 0
    return s
end

local function now_playing(s)
    if not s or not s.title or s.title == "" then return _("Nothing playing") end
    local mark = s.st == 1 and "▶ " or "❚❚ "
    if s.artist and s.artist ~= "" then
        return mark .. s.title .. " · " .. s.artist
    end
    return mark .. s.title
end

local function notify(text)
    Notification:notify(text, Notification.SOURCE_ALWAYS_SHOW)
end

local function run_sleeve()
    local input = Device.input
    local paths = {}
    for path in pairs(input.opened_devices or {}) do
        table.insert(paths, path)
    end
    for _, path in ipairs(paths) do
        input:close(path)
    end
    logger.info("Sleeve: released input", table.concat(paths, " "))

    os.execute(LAUNCHER .. " --fg")

    for _, path in ipairs(paths) do
        local ok, err = pcall(input.open, input, path)
        if not ok then logger.warn("Sleeve: could not reopen", path, err) end
    end
    UIManager:setDirty("all", "full")
end

function Sleeve:onDispatcherRegisterActions()
    Dispatcher:registerAction("sleeve_open", { category = "none", event = "SleeveOpen", title = _("Sleeve: open player"), general = true })
    Dispatcher:registerAction("sleeve_toggle", { category = "none", event = "SleeveToggle", title = _("Sleeve: play / pause"), general = true })
    Dispatcher:registerAction("sleeve_next", { category = "none", event = "SleeveNext", title = _("Sleeve: next track"), general = true })
    Dispatcher:registerAction("sleeve_prev", { category = "none", event = "SleevePrev", title = _("Sleeve: previous track"), general = true })
    Dispatcher:registerAction("sleeve_vol_up", { category = "none", event = "SleeveVolUp", title = _("Sleeve: volume up"), general = true })
    Dispatcher:registerAction("sleeve_vol_down", { category = "none", event = "SleeveVolDown", title = _("Sleeve: volume down"), general = true })
    Dispatcher:registerAction("sleeve_now", { category = "none", event = "SleeveNow", title = _("Sleeve: show what's playing"), general = true })
end

function Sleeve:init()
    self:onDispatcherRegisterActions()
    self.ui.menu:registerToMainMenu(self)
end

function Sleeve:onSleeveOpen()
    UIManager:nextTick(run_sleeve)
    return true
end

-- After a control, show what's playing now (the player needs a moment to switch).
local function act_and_tell(cmd)
    ctl(cmd)
    UIManager:scheduleIn(0.4, function() notify(now_playing(status())) end)
end

function Sleeve:onSleeveToggle() act_and_tell("TOGGLE"); return true end
function Sleeve:onSleeveNext() act_and_tell("NEXT"); return true end
function Sleeve:onSleevePrev() act_and_tell("PREV"); return true end
function Sleeve:onSleeveNow() notify(now_playing(status())); return true end

local function volume(delta)
    local s = status()
    local v = math.max(0, math.min(100, ((s and s.vol) or 70) + delta))
    ctl("VOL " .. v)
    notify(T(_("Volume %1%"), v))
end
function Sleeve:onSleeveVolUp() volume(10); return true end
function Sleeve:onSleeveVolDown() volume(-10); return true end

local function sleep_label(s)
    if not s or s.sleep == 0 then return _("Sleep timer: off") end
    if s.sleep == -1 then return _("Sleep timer: end of track") end
    if s.sleep == -2 then return _("Sleep timer: end of queue") end
    return T(_("Sleep timer: %1 min left"), math.ceil(s.sleep / 60))
end

-- The plugin was put in by itself: fetch the player.
local function install()
    local NetworkMgr = require("ui/network/manager")
    NetworkMgr:runWhenOnline(function()
        local wait = InfoMessage:new{ text = _("Installing Sleeve. This takes a minute.") }
        UIManager:show(wait)
        UIManager:forceRePaint()
        local f = io.popen("sh '" .. HERE .. "install.sh' 2>&1")
        local said = f and f:read("*a") or ""
        if f then f:close() end
        UIManager:close(wait)
        UIManager:show(InfoMessage:new{ text = said:match("([^\n]+)%s*$") or _("Nothing happened.") })
    end)
end

function Sleeve:addToMainMenu(menu_items)
    if not io.open(BIN) then
        menu_items.sleeve = { text = _("Install Sleeve music player"), sorting_hint = "tools", callback = install }
        return
    end
    local function refresh(menu)
        if menu then menu:updateItems() end
    end
    local function control(text, cmd)
        return {
            text = text,
            keep_menu_open = true,
            callback = function(menu) ctl(cmd); UIManager:scheduleIn(0.4, function() refresh(menu) end) end,
        }
    end
    local function sleep_item(text, arg)
        return {
            text = text,
            callback = function() ctl("SLEEP " .. arg); notify(sleep_label(status())) end,
        }
    end
    menu_items.sleeve = {
        text = _("Sleeve music player"),
        sorting_hint = "tools",
        sub_item_table = {
            {
                text = _("Open Sleeve"),
                callback = function(menu)
                    if menu then menu:closeMenu() end
                    -- paint the closed menu before Sleeve saves the screen
                    UIManager:forceRePaint()
                    UIManager:nextTick(run_sleeve)
                end,
                separator = true,
            },
            {
                text_func = function() return now_playing(status()) end,
                keep_menu_open = true,
                callback = function(menu) refresh(menu) end,
            },
            control(_("Play / pause"), "TOGGLE"),
            control(_("Next track"), "NEXT"),
            control(_("Previous track"), "PREV"),
            {
                text_func = function()
                    local s = status()
                    return T(_("Volume: %1%"), s and s.vol or "–")
                end,
                sub_item_table = {
                    { text = _("Louder"), keep_menu_open = true, callback = function(menu) volume(10); refresh(menu) end },
                    { text = _("Quieter"), keep_menu_open = true, callback = function(menu) volume(-10); refresh(menu) end },
                },
            },
            {
                text_func = function() return sleep_label(status()) end,
                sub_item_table = {
                    sleep_item(_("15 minutes"), "15"),
                    sleep_item(_("30 minutes"), "30"),
                    sleep_item(_("45 minutes"), "45"),
                    sleep_item(_("1 hour"), "60"),
                    sleep_item(_("End of track"), "track"),
                    sleep_item(_("End of queue"), "queue"),
                    sleep_item(_("Off"), "0"),
                },
                separator = true,
            },
            {
                text = _("Stop music"),
                callback = function() ctl("QUIT"); notify(_("Music stopped")) end,
            },
        },
    }
end

return Sleeve
