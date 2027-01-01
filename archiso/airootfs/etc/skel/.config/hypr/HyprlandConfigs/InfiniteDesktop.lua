-- InfiniteDesktop.lua
--
-- 6. Layout "infinite": wie floating, aber die Arbeitsflaeche hat keine Raender. Alle Fenster
-- liegen auf einer grossen Flaeche, die man verschiebt (= alle Fenster gemeinsam bewegen).
--   Super+Alt+6          an / aus
--   Super+Shift+LMB      Flaeche ziehen
--   Super+WASD           wie gewohnt; liegt das Ziel ausserhalb, wird die Flaeche nachgezogen
--   Super+Alt+E          aktives Fenster in die Mitte holen
-- Verschieben/Resizen einzelner Fenster: unveraendert (Super+LMB/RMB, Super+Shift+WASD).
-- Umgeschaltet wird in LayoutSwitcher.sh (schreibt "infinite" in die Floating-Flag-Datei).

local MainMod = "SUPER"
local FlagFile = os.getenv("HOME") .. "/.cache/hypr/floating_mode_active"
local DragTimer, LastCursor

local function IsInfinite()
    local File = io.open(FlagFile, "r")
    if not File then
        return false
    end
    local Text = File:read("*l")
    File:close()
    return Text == "infinite"
end

local function Pair(Value)
    if type(Value) ~= "table" then
        return 0, 0
    end
    return Value.x or Value[1] or 0, Value.y or Value[2] or 0
end

-- Alle floatenden Fenster des aktiven Workspace um (Dx, Dy) verschieben. Gepinnte bleiben stehen.
local function PanCanvas(Dx, Dy)
    local Workspace = hl.get_active_workspace()
    if not Workspace or (Dx == 0 and Dy == 0) then
        return
    end
    for _, Window in pairs(hl.get_windows()) do
        if Window.floating and not Window.pinned and Window.workspace and Window.workspace.id == Workspace.id then
            hl.dispatch(hl.dsp.window.move({ x = Dx, y = Dy, relative = true, window = "address:" .. Window.address }))
        end
    end
end

local function CenterOn(Window)
    local Monitor = hl.get_active_monitor()
    if not Window or not Monitor or not Window.floating then
        return
    end
    local X, Y = Pair(Window.at)
    local Width, Height = Pair(Window.size)
    local Scale = Monitor.scale or 1
    PanCanvas(math.floor(Monitor.x + Monitor.width / Scale / 2 - (X + Width / 2)),
              math.floor(Monitor.y + Monitor.height / Scale / 2 - (Y + Height / 2)))
end

local function IsOffscreen(Window)
    local Monitor = hl.get_active_monitor()
    if not Monitor then
        return false
    end
    local X, Y = Pair(Window.at)
    local Width, Height = Pair(Window.size)
    local Scale = Monitor.scale or 1
    return X + Width <= Monitor.x or Y + Height <= Monitor.y
        or X >= Monitor.x + Monitor.width / Scale or Y >= Monitor.y + Monitor.height / Scale
end

local function StopDrag()
    if DragTimer then
        DragTimer:set_enabled(false)
        DragTimer = nil
    end
end

local function StartDrag()
    if not IsInfinite() or DragTimer then
        return
    end
    LastCursor = hl.get_cursor_pos()
    if not LastCursor then
        return
    end
    local Ticks = 0
    DragTimer = hl.timer(function()
        local Cursor = hl.get_cursor_pos()
        Ticks = Ticks + 1
        -- Sicherheitsnetz: falls das Loslassen nie ankommt, nach 30 s aufhoeren.
        if not Cursor or Ticks > 1875 then
            StopDrag()
            return
        end
        PanCanvas(math.floor(Cursor.x - LastCursor.x), math.floor(Cursor.y - LastCursor.y))
        LastCursor = { x = LastCursor.x + math.floor(Cursor.x - LastCursor.x), y = LastCursor.y + math.floor(Cursor.y - LastCursor.y) }
    end, { timeout = 16, type = "repeat" })
end

hl.bind(MainMod .. " + SHIFT + mouse:272", StartDrag)
-- ignore_mods: auch wenn Super/Shift vor der Maustaste losgelassen werden. non_consuming: Apps
-- bekommen das Loslassen der linken Taste weiterhin.
hl.bind("mouse:272", StopDrag, { release = true, ignore_mods = true, non_consuming = true })

hl.bind(MainMod .. " + ALT + 6", hl.dsp.exec_cmd("bash ~/.config/hypr/LayoutSwitcher.sh infinite"))
hl.bind(MainMod .. " + ALT + e", function()
    if IsInfinite() then
        CenterOn(hl.get_active_window())
    end
end)

-- Fokus (WASD, Alt+Tab, Leiste) auf ein Fenster ganz ausserhalb des Bildschirms: hinfahren.
hl.on("window.active", function()
    if not IsInfinite() or DragTimer then
        return
    end
    local Window = hl.get_active_window()
    if Window and Window.floating and IsOffscreen(Window) then
        CenterOn(Window)
    end
end)
