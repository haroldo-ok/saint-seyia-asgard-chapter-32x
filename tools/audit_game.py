#!/usr/bin/env python3
"""Audit Saint Seiya RPG - Asgard Chapter (RM2K3) prior to porting.
Counts maps, events, event-command opcodes, battles, and inventories assets.
Opcode names from EasyRPG Player / liblcf (Cmd enum)."
"""
import glob, os, re, sys
from collections import Counter
import xml.etree.ElementTree as ET

XML = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..', 'data-xml')

# RM2K(3) event codes: name for known ones (from liblcf Cmd)
CODES = {
    0:"END", 10:"CallCommonEvent", 1000:"END2", 1001:"ShowMessage", 1002:"MessageOptions",
    1003:"SetFaceGraphic", 1004:"Wait", 11010:"ShowChoice", 10110:"ChoiceCase", 20110:"ChoiceCancel",
    20111:"EndChoice", 1005:"NumberInput", 1006:"ChangeSwitch", 1007:"ChangeVar", 1008:"Timer",
    1009:"ChangeGold", 1010:"ChangeItems", 1011:"ChangeParty", 1012:"ChangeExp", 1013:"ChangeLevel",
    1014:"ChangeParam", 1015:"ChangeSkills", 1016:"ChangeEquip", 1017:"ChangeHP", 1018:"ChangeSP",
    1019:"ChangeCondition", 1020:"FullHeal", 1021:"SimulatedAttack", 1022:"ChangeHeroName",
    1023:"ChangeHeroTitle", 1024:"ChangeSprite", 1025:"ChangeActorFace", 1026:"ChangeVehicleGraphic",
    1027:"ChangeSystemBGM", 1028:"ChangeSystemSFX", 1029:"ChangeSystemGraphics", 1030:"ChangeScreenTransition",
    1031:"StartBattle", 1032:"OpenShop", 1033:"ShowInn", 1034:"EnterHeroName", 1035:"Teleport",
    1036:"MemorizeLocation", 1037:"RecallToLocation", 1038:"EnterExitVehicle", 1039:"SetVehicleLocation",
    1040:"ChangeEventLocation", 1041:"TradeEventLocations", 1042:"StoreTerrainID", 1043:"StoreEventID",
    1044:"EraseScreen", 1045:"ShowScreen", 1046:"TintScreen", 1047:"FlashScreen", 1048:"ShakeScreen",
    1049:"PanScreen", 1050:"WeatherEffects", 1051:"ShowPicture", 1052:"MovePicture", 1053:"ErasePicture",
    1054:"ShowBattleAnim", 1055:"SpriteTransparency", 1056:"FlashSprite", 1057:"MoveEvent",
    1058:"ProceedWithMovement", 1059:"PlayMovie", 1060:"KeyInput", 1061:"ChangeTileset", 1062:"ChangeBGM",
    1063:"PlayBGM", 1064:"FadeOutBGM", 1065:"PlaySound", 1066:"PlayMovie2", 1067:"MemorizeBGM", 1068:"PlayMemorizedBGM",
    1069:"OpenLoadMenu", 1070:"OpenSaveMenu", 1071:"OpenMainMenu", 1072:"ForkCondition",
    10420:"ElseBranch", 20420:"EndBranch", 1073:"Label", 1074:"JumpToLabel", 1075:"Loop", 1076:"BreakLoop",
    1077:"EndLoop", 1078:"EraseEvent", 1079:"CallEvent", 1080:"Comment", 1081:"CommentLine", 1082:"GameOver",
    1083:"ReturnToTitle", 1084:"ChangeMonsterHP", 1085:"ChangeMonsterSP", 1086:"ChangeMonsterCondition",
    1087:"ShowHiddenMonster", 1088:"ChangeBattleBG", 1089:"ShowBattleAnim_B", 1090:"ConditionalBranch_B",
    1091:"Label_B", 1092:"JumpToLabel_B", 1093:"Loop_B", 1094:"BreakLoop_B", 1095:"EndLoop_B",
    # RM2K3 specials
    1130:"MamTx? dobaline", 5001:"OpenMenu2",
}

def iter_commands(root):
    for ec in root.iter('EventCommand'):
        code = int(ec.findtext('code','0'))
        yield code

def main():
    opcodes = Counter(); triggers = Counter(); maps = {}
    total_events = 0; total_pages = 0
    for f in sorted(glob.glob(os.path.join(XML, 'Map*.emu'))):
        m = re.search(r'Map(\d+)\.emu', f).group(1)
        try:
            root = ET.parse(f).getroot()
        except Exception as e:
            print(f'{f}: PARSE FAIL {e}'); continue
        lmu = root.find('.//LmuMapUnit') or root
        w = lmu.findtext('width'); h = lmu.findtext('height')
        evs = lmu.findall('.//events/Event')
        npages = 0
        for ev in evs:
            pages = ev.findall('.//event_pages/EventPage')
            npages += len(pages)
            for pg in pages:
                tr = pg.findtext('condition/trigger') or pg.findtext('trigger') or '?'
            # trigger is inside condition block in lcf xml for pages
        for code in iter_commands(root):
            opcodes[code] += 1
        name = (lmu.findtext('chipset_id'),)
        maps[m] = dict(w=w, h=h, nev=len(evs), npages=npages)
        total_events += len(evs); total_pages += npages
    # common events in ldb
    ldb = ET.parse(os.path.join(XML, 'RPG_RT.edb')).getroot()
    common = ldb.findall('.//common_events/CommonEvent')
    common_cmds = Counter()
    for ce in common:
        for code in iter_commands(ce):
            common_cmds[code] += 1; opcodes[code] += 1
    n_actors = len(ldb.findall('.//actors/Actor'))
    n_troops = len(ldb.findall('.//troops/Troop'))
    n_enemies = len(ldb.findall('.//enemies/Enemy'))
    n_skills = len(ldb.findall('.//skills/Skill'))
    n_items = len(ldb.findall('.//items/Item'))
    n_switches = len(ldb.findall('.//switches/Switch'))
    n_vars = len(ldb.findall('.//variables/Variable'))
    n_anim = len(ldb.findall('.//animations/Animation'))
    n_terrains = len(ldb.findall('.//terrains/Terrain'))
    n_chipsets = len(ldb.findall('.//chipsets/Chipset'))
    print("==== Saint Seiya RPG: Asgard Chapter — audit ====")
    print(f"Maps: {len(maps)}  events: {total_events}  pages: {total_pages}")
    print(f"Common events: {len(common)}  actors: {n_actors} troops: {n_troops} enemies: {n_enemies}")
    print(f"skills: {n_skills} items: {n_items} switches: {n_switches} vars: {n_vars} anims: {n_anim}")
    print(f"terrains: {n_terrains} chipsets: {n_chipsets}")
    print("\n---- opcode coverage (all events) ----")
    total = sum(opcodes.values())
    print(f"total event commands: {total}")
    for code, cnt in opcodes.most_common(50):
        print(f"  {code:5d} {CODES.get(code,'?'):24s} {cnt:6d}  {100*cnt/total:5.1f}%")
    # map size table for the biggest maps
    big = sorted(maps.items(), key=lambda kv: int(kv[1]['w'] or 0)*int(kv[1]['h'] or 0), reverse=True)[:12]
    print("\n---- biggest maps ----")
    for m, d in big:
        print(f"  Map{m}: {d['w']}x{d['h']} events={d['nev']} pages={d['npages']}")

main()
