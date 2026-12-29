# The save system!


So we have our TVSL!
And now we take that and put a "TrafkTux" program in that inside of a savefile!

EVERY user configurable stuff HAS to be in there.

|UserConfigs|

|TrafkTuxBar|
- i:OverScreenPx = 15
||TrafkTuxBar||

|TrafkTuxLauncher|
|AppLauncher|
//and here all of the user sorted apps
||AppLauncher||
||TrafkTuxLauncher||
||UserConfigs||

|InstalledPrograms|

|MustHave|
- s:"discord" = pacman
- s:"flashpoint-launcher-bin" = aur
||MustHave||
||InstalledPrograms||

something like this!

AND obviosly we save everything else the user has on their system EXCLUDING files ofc.

But we will save for example:
1. what programs they have installed
in 2 categories: MustHaveApps | AllOtherApps

Why? because you will be able to load that config on system live boot or installation! and the file has all configs so you can reinstall trafktux and not loose your settings! and apps that you previosly have installed via pacman, aur or flatpak (or even other apps if they are easy to store. not steam no that would be too difficult.)

What else can we save besides configs of all sorts (we save the instructions for the apps, if we set a wallpaper we will not save the lua code but how it got set. same with like devices or like light or dark mode. the settings not the code, that makes reading and writing also easier as the app does the configs.)?
I mean sorted apps in AppLauncher, controller and battery options, etc.

We can also save the passwords of the passwordmanager. maybe that one has not been written yet.


So you can load the config upon live boot. before any app loads configs, it just uses the standard values and does not create any config anymore. only if the user does not have a TVSL file it will create one in .local/share/TrafkHopEntertainment/  (hopefully i wrote that correctly). this is the trafkhop games folder. here lies the universal trafkhop save file. when creating the savefile you need to input a save file name ofc. after that everything will be saved in there and if missing, asking the load/create again.
app installation only works in liveboot automaticly with a confirm. on first boot it is the same, but after that you will need to go into the apps and shortcuts tab to press the TVSL MustHave | OtherApps | AllApps install button. there you can also DELETE the save of TrafkTux or the whole savefile.


(Local Save File also supported if not wanting to create such file. then it will be created under .local/share/THE/TrafkTux/).
