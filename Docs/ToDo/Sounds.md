# Sounds

## Aus der README

- Finish System Sounds - tortenboxer
  - Bar and launcher now call `SoundCenter.sh <Event>` with the exact event names (the daemon only knows PascalCase: Click, RightClick, MiddleClick, Open, Close, FocusChange, Pip, Minimize, LayoutSwitch, Dunst, Error, Toggle, Enter). Still to check: every other script (PictureInPicture.sh, LayoutSwitcher.sh, HideAll.sh, RofiTrafkBubbleMenus.c, Controls.lua ...) for the removed `soundctl.sh` or lowercase event names: `grep -rn soundctl ~/.config`
  - No sound files yet for `Pip` and `Toggle` (those events stay silent until `Pip.ogg` / `Toggle.ogg` exist in `~/.config/hypr/Sounds/`)
- Transfer all sound related stuff in SoundCenter

## Sound-Liste

- switch focus
- open app
- close app
- pip $\checkmark$
- hide app $\checkmark$
- unhide app $\checkmark$
- fullscreen 1
- fullscreen 2
- change layout
- resize with wasd and mouse
- floating window snap

- hideall apps

- screenshot

- shutdown
- login (after sddm)
- suspend
- lock
- reboot
- logout

- Battery begins charging $\checkmark$
- battery not charging anymore $\checkmark$

- battery getting weak (3 play for 10% 2 play for 5% 1 play for 3%2%and1%)


Launcher + widgets only:
- enter folder/unterwidget
- go back a folder / unterwidget
- switch page / widet tab / widget
- hover over bubbles /in settings widget over entrys / same in the trafktuxbar. Also the same sound for wasd arrow keys navigation in widgets and launcher.
- click on button or anything else.

- bar shows
- bar hides

- hyprexpo opens

- workspace switch

- change wallpaper

- change volume (via keys and widgets as always)

- change brightness

- device connected, device disconnected, device discovered, drive connected / erkannt, drive disconnected, controller connect / disconnect / etc
Every possible thing connecting or disconnecting!
$\checkmark$ $\checkmark$

- internet connect
- internet disconnect


- widgets termin notification 3 days before, 1 day before, 3 hours before and on time. new thing in widgets to implement and it needs to notify 5 minutes after startup if needed notify was not sent on time. z.b. 3 day notify on 2 days before appointment. z.b. if pc was not running at the time. (custom benachrichtigung as well ofc. a sound alone is not enough. new little thing: the notify should display the appointment text!) (oh yea, the 3 hours... has to be configurable via widgets from 1 to 5 hours!! ohhhh yea if it is possible, you may enter the hours notification in the calender on a per entry basis!!!!)
  $\checkmark \checkmark \checkmark$

- Widgets Clock
  1. second tick. plays the sound every second. explains itself.
  2. Hour sound: plays when the full hour is reached. if its 1 o clock the sound is played once. if its 13 o clock its played 13 times. if its 0 o clock 24 times, etc.
  3. Quarter Hour tick: plays every 15 minutes. 15 after is 1 play, 30 after is 2 play and 45 after is 3 plays.
  4. Options: all 3 sounds can be always, clock widget open only and never.
  $\checkmark \checkmark \checkmark$

---
Add notification sounds to all sorts of things:
in widgets for all kinds of things: apperance theme, wallpaper, res, tailscale, ALLES mögliche braucht notifications.

- Benachrichtigung:
- normal


- launcher reloading

- updates available for pacman / aur / flatpak     (new daemon very small and lightweight. implement in widgets) -> this is the at the time current sound.
  $\checkmark$
- settings (display, bar, launcher, language, clock, privacy, etc. everything not listed below. only more important things should get a notification, not every small detail. things listed in this klammer are also not final in the decision. there are some that do not need a notification. decide yourself)
- light dark theme
- wallpaper
- tailscale
- clamav

// dies sind verschiedene sounds für benachrichtungen. nicht verwechseln mit was anderm. mehrere sounds für die notifications.
