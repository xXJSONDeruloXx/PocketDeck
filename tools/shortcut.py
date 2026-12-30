"""shortcut.py <file>: writes the shortcut that Start Steam runs on mobile data. iOS lets only the Shortcuts app switch that off. No conditions in it: iOS 27
refuses an "If" that was not made in its editor. iOS takes no unsigned shortcut, so a Mac signs it into the app:
shortcuts sign --mode anyone --input <file> --output "app/DroidDeck Mobile Data.shortcut" """
import plistlib
import sys


def act(name, **parameters):
    return {"WFWorkflowActionIdentifier": "is.workflow.actions." + name, "WFWorkflowActionParameters": parameters}


with open(sys.argv[1], "wb") as f:
    plistlib.dump({
        "WFWorkflowMinimumClientVersion": 900, "WFWorkflowMinimumClientVersionString": "900", "WFWorkflowClientVersion": "2302.0.4",
        "WFWorkflowIcon": {"WFWorkflowIconStartColor": 463140863, "WFWorkflowIconGlyphNumber": 59511},
        "WFWorkflowImportQuestions": [], "WFWorkflowTypes": [], "WFWorkflowInputContentItemClasses": [], "WFWorkflowHasShortcutInputVariables": False,
        "WFWorkflowActions": [
            act("cellulardata.set", OnValue=False),
            act("openurl", **{"WFInput": "droiddeck://", "Show-WFInput": True}),
            act("delay", WFDelayTime=20.0),
            act("cellulardata.set", OnValue=True)],
    }, f, fmt=plistlib.FMT_BINARY)
