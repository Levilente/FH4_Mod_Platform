import re, os, xml.etree.ElementTree as ET
PKG='/home/hatch/workspace/fh4-ui/pkg/mediapc'; UI='/home/hatch/workspace/fh4-ui/ui/Scenes/Anthem'
ANTHEM=PKG+'/UI/Scenes/Anthem'
def read(p): return open(p,encoding='utf-8').read()
def write(p,s): open(p,'w',encoding='utf-8').write(s)

# --- Installed mods page (HUD): one row per mod ---
mods=[('Autoshow','1.0.0','Every car available in the autoshow. A: settings.'),
('Hello','1.0.0','Platform test mod. A: settings.'),
('Uiprobe','1.0.0','UI anchor probe. A: settings.'),
('LiveryMod','1.0.0','PNG pictures as livery decals. A: settings.'),
('Probe','1.0.0','Read-only anchor probe. A: settings.')]
s=read(ANTHEM+'/A_HUDOptions.xaml')
s=s.replace('Content="MODS"','Content="INSTALLED MODS"')
# data items descriptions for first five
keys=['Camera','Map','Anna','QuickChat','Timers']
for (name,ver,desc),k in zip(mods,keys):
    s=re.sub(r'(<local:TileMenuDataItem x:Key="A_DataItem_%s"\s+Heading=")[^"]*("\s+Description=")[^"]*(")'%k,
             r'\g<1>%s %s\g<2>%s\g<3>'%(name,ver,desc),s,count=1)
# spinner rows: first 5 visible relabelled, rest collapsed
rows=list(re.finditer(r'<local:SpinnerControl[^>]*/>',s))
# rebuild from end
for idx in range(len(rows)-1,-1,-1):
    m=rows[idx]; tag=m.group(0)
    if idx<5:
        name,ver,_=mods[idx]
        tag=re.sub(r'Label="[^"]*"','Label="%s %s"'%(name,ver),tag)
        tag=tag.replace(' Visibility="Collapsed"','')
    else:
        if 'Visibility=' in tag: tag=re.sub(r'Visibility="[^"]*"','Visibility="Collapsed"',tag)
        else: tag=tag[:-2]+' Visibility="Collapsed" />'
    s=s[:m.start()]+tag+s[m.end():]
# sliders collapsed
def collapse_slider(m):
    tag=m.group(0)
    if 'Visibility=' in tag: return re.sub(r'Visibility="[^"]*"','Visibility="Collapsed"',tag)
    return tag
s=re.sub(r'<Slider[^>]*?/>',collapse_slider,s,flags=re.S)
write(ANTHEM+'/A_HUDOptions.xaml',s); ET.fromstring(s); print('HUD ok')

# --- per-mod / all / updates / about pages from vanilla options XAMLs ---
pages=[
 ('A_AudioOptions.xaml','SETTINGS / AUTOSHOW',['Enabled','All cars']),
 ('A_AssistOptions.xaml','SETTINGS / HELLO',['Enabled','Log on start']),
 ('A_AccessibilityOptions.xaml','SETTINGS / UIPROBE',['Enabled','Verbose log']),
 ('A_VideoOptions.xaml','SETTINGS / LIVERYMOD',['Enabled']),
 ('A_AdvancedControllerOptions.xaml','ALL SETTINGS',['Autoshow','Autoshow: all cars','Hello','Hello: log','Uiprobe','Uiprobe: verbose','LiveryMod','Probe']),
 ('A_OnlineEventOptions.xaml','UPDATES',['Check on start']),
]
for fn,title,labels in pages:
    s=read(UI+'/'+fn)
    s=re.sub(r'Content="\{local:Loc ScreenTitles\.[^"]*\}"','Content="%s"'%title,s,count=1)
    rows=list(re.finditer(r'<local:SpinnerControl[^>]*/>',s))
    for idx in range(len(rows)-1,-1,-1):
        m=rows[idx]; tag=m.group(0)
        if idx<len(labels):
            if 'Label="' in tag: tag=re.sub(r'Label="[^"]*"','Label="%s"'%labels[idx],tag)
            else: tag=tag.replace('<local:SpinnerControl','<local:SpinnerControl Label="%s"'%labels[idx],1)
            tag=tag.replace(' Visibility="Collapsed"','')
        else:
            if 'Visibility=' in tag: tag=re.sub(r'Visibility="[^"]*"','Visibility="Collapsed"',tag)
            else: tag=tag[:-2]+' Visibility="Collapsed" />'
        s=s[:m.start()]+tag+s[m.end():]
    s=re.sub(r'<Slider[^>]*?/>',collapse_slider,s,flags=re.S)
    write(ANTHEM+'/'+fn,s); ET.fromstring(s); print(fn,'ok rows',len(rows))
# About: GameOptions tiles relabel first headings
s=read(UI+'/A_GameOptions.xaml')
s=re.sub(r'Content="\{local:Loc ScreenTitles\.[^"]*\}"','Content="ABOUT"',s,count=1)
s=s.replace('Heading="{local:Loc TiledMenus.IDS_Options_TileTitle_Difficulty}"','Heading="FH4 Mod Platform 4.2.0"',1)
s=s.replace('Description="{local:Loc TiledMenus.IDS_Options_TileText_Difficulty}"','Description="By Levilente. FH3 Mod Platform parity port."',1)
write(ANTHEM+'/A_GameOptions.xaml',s); ET.fromstring(s); print('about ok')

# --- PauseMenu tab tiles distinct commands ---
s=read(ANTHEM+'/A_PauseMenu.xaml')
for tile,cmd in [('PART_Button_Mods_Updates','AchievementsCommand'),('PART_Button_Mods_About','WhatsNewCommand'),('PART_Button_Mods_AllSettings','PhotoModeCommand')]:
    s=re.sub(r'(x:Name="%s"[^>]*Command="\{Binding )ExtrasCommand'%tile,r'\g<1>%s'%cmd,s,count=1)
write(ANTHEM+'/A_PauseMenu.xaml',s); ET.fromstring(s); print('pause menu ok')

# --- stateflow pause.xml ---
s=read(PKG+'/stateflow/pause.xml')
s=s.replace('<exit id="stats" target="stats" />','<exit id="stats" target="_my_profile_flow.enter_updates" />')
s=s.replace('<exit id="season_planner" target="_current_season_sellsheet_flow" />','<exit id="season_planner" target="_my_profile_flow.enter_about" />')
s=s.replace('<exit id="barn_finds" target="pause_not_implemented" />','<exit id="barn_finds" target="_my_profile_flow.enter_all_settings" />')
s=s.replace('<entry id="enter_mods" target="hud_options" />',
 '<entry id="enter_mods" target="hud_options" />\n    <entry id="enter_updates" target="updates_page" />\n    <entry id="enter_about" target="about_page" />\n    <entry id="enter_all_settings" target="all_settings_page" />')
s=s.replace('''    <node id="hud_options" state="ui_screens.show_hud_options">
      <exit id="back" target="did_enter_for_online_options" />
    </node>''',
'''    <node id="hud_options" state="ui_screens.show_hud_options">
      <exit id="back" target="did_enter_for_online_options" />
      <exit id="audio" target="mod_autoshow_page" />
      <exit id="assists" target="mod_hello_page" />
      <exit id="accessibility" target="mod_uiprobe_page" />
      <exit id="video" target="mod_livery_page" />
      <exit id="advanced_controller_options" target="all_settings_page" />
    </node>
    <node id="mod_autoshow_page" state="ui_screens.show_audio_options"><exit id="back" target="hud_options" /></node>
    <node id="mod_hello_page" state="ui_screens.show_assist_options"><exit id="back" target="hud_options" /></node>
    <node id="mod_uiprobe_page" state="ui_screens.show_accessibility_options"><exit id="back" target="hud_options" /></node>
    <node id="mod_livery_page" state="ui_screens.show_video_options"><exit id="back" target="hud_options" /></node>
    <node id="all_settings_page" state="ui_screens.show_advanced_controller_options"><exit id="back" target="hud_options" /></node>
    <node id="updates_page" state="ui_screens.show_online_event_options"><exit id="back" target=".exit" /></node>
    <node id="about_page" state="ui_screens.show_game_options"><exit id="back" target=".exit" /></node>''')
write(PKG+'/stateflow/pause.xml',s); ET.fromstring(s); print('pause.xml ok')

# --- ui_screens: hud transitions + missing states ---
s=read(PKG+'/stateflow/ui_screens.xml')
s=s.replace('''  <state id="show_hud_options">
    <entry target="." />
    <exit id="back" />

    <behavior id="UIPageHudOptions">
      <transition id="back" target=".back" />
    </behavior>''',
'''  <state id="show_hud_options">
    <entry target="." />
    <exit id="back" />
    <exit id="audio" />
    <exit id="assists" />
    <exit id="accessibility" />
    <exit id="video" />
    <exit id="advanced_controller_options" />

    <behavior id="UIPageHudOptions">
      <transition id="back" target=".back" />
      <transition id="audio" target=".audio" />
      <transition id="assists" target=".assists" />
      <transition id="accessibility" target=".accessibility" />
      <transition id="video" target=".video" />
      <transition id="advanced_controller_options" target=".advanced_controller_options" />
    </behavior>''')
for st,beh in [('show_accessibility_options','UIPageAccessibilityOptions'),('show_online_event_options','UIPageOnlineEventOptions'),('show_game_options','UIPageGameOptionsMenu')]:
    if 'id="%s"'%st not in s:
        s=s.replace('  <state id="lock_map">',
        '  <state id="%s">\n    <entry target="." />\n    <exit id="back" />\n    <behavior id="%s">\n      <transition id="back" target=".back" />\n    </behavior>\n  </state>\n\n  <state id="lock_map">'%(st,beh),1)
write(PKG+'/stateflow/ui_screens.xml',s); ET.fromstring(s); print('ui_screens ok')
