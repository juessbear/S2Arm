#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""Source wiring checks only; not a JVM or Android UI acceptance test."""
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET
root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
activity = (root / 'android/app/src/main/java/org/s2arm/android/MainActivity.java').read_text()


def body(signature):
    assert signature in activity, 'missing ' + signature
    return activity.split(signature, 1)[1].split('\n    }\n', 1)[0]


load = body('private void loadTouchLayout()')
assert 'applyCameraControl();' in load, 'a layout load does not apply the camera choice'
assert (load.index('touchPad.setBehavior(behavior);') < load.index('applyCameraControl();')
        < load.index('touchPad.setLayout(saved);')), 'camera choice must follow the behaviour and precede the layout'
choose = body('private void chooseCameraControl(CameraControl next)')
assert (choose.index('cameraControl = next;') < choose.index('applyCameraControl();')
        < choose.index('CameraControl.write(')), 'a choice applies to the live pad before it is saved'
assert 'if (cameraControl == null)' in body('private CameraControl cameraControl()'), 'the choice must stay in memory'

assert 'applyLeftStick();' in load, 'a layout load does not apply the left stick choice'
assert (load.index('touchPad.setBehavior(behavior);') < load.index('applyLeftStick();')
        < load.index('touchPad.setLayout(saved);')), 'left stick choice must follow the behaviour and precede the layout'
choose = body('private void chooseLeftStick(boolean next)')
assert (choose.index('leftStick = next;') < choose.index('applyLeftStick();')
        < choose.index('LeftStickMode.write(')), 'a left stick choice applies to the live pad before it is saved'
assert 'if (leftStick == null)' in body('private boolean leftStick()'), 'the left stick choice must stay in memory'
assert ('touchPad.setLeftStickFollow(leftStickAvailable() && leftStick());'
        in body('private void applyLeftStick()')), 'a preset with its own left stick action must turn the mode off'
menu = body('private void showTouchMenu()')
assert (menu.index('if (leftStickAvailable())') < menu.index('chooseLeftStick(!')
        < menu.index('if (cameraControlAvailable())')), 'the left stick row sits above the camera row, only when offered'

KEYS = ('touch_camera_stick', 'touch_camera_swipe', 'touch_camera_sensitivity', 'touch_camera_sensitivity_item',
        'touch_camera_save_failed', 'touch_left_stick_fixed', 'touch_left_stick_follow', 'touch_left_stick_save_failed')
english = None
for locale in ('values', 'values-zh', 'values-b+zh+Hant', 'values-es', 'values-fr', 'values-ja'):
    strings = ET.parse(root / 'android/app/src/main/res' / locale / 'strings.xml')
    found = {}
    for key in KEYS:
        nodes = strings.findall(f"string[@name='{key}']")
        assert len(nodes) == 1 and nodes[0].text, locale + ': ' + key
        found[key] = sorted(re.findall(r'%\d+\$[sd]|%%', nodes[0].text))
    english = english or found
    assert found == english, locale + ': placeholders differ from English'
print('camera control wiring: ok')
