"""Gera o modelo AAS V3 (JSON) do exemplo sinaleiro. Uso: python3 gerar_modelo.py main/sinaleiro_aas.json"""
import json, sys

def prop(id_short, vtype, value, desc=None):
    p = {"modelType": "Property", "idShort": id_short, "valueType": vtype, "value": value}
    if desc:
        p["description"] = [{"language": "en", "text": desc}]
    return p

def smc(id_short, elements, desc=None):
    c = {"modelType": "SubmodelElementCollection", "idShort": id_short, "value": elements}
    if desc:
        c["description"] = [{"language": "en", "text": desc}]
    return c

def submodel(sm_id, id_short, desc, elements):
    return {"modelType": "Submodel", "id": sm_id, "idShort": id_short, "kind": "Instance",
            "description": [{"language": "en", "text": desc}], "submodelElements": elements}

sms = [
    submodel("urn:example:sm:nameplate:001", "Nameplate", "Static identification data of the traffic light.", [
        prop("ManufacturerName", "xs:string", "esp_aas_core example"),
        prop("ProductDesignation", "xs:string", "Traffic light controller"),
        prop("SerialNumber", "xs:string", "TL-0001"),
        prop("FirmwareVersion", "xs:string", "", "Filled in by the firmware at boot."),
    ]),
    submodel("urn:example:sm:configuration:001", "Configuration",
             "Parameters read by the firmware at boot: change the model, not the code.", [
        smc("Timing", [
            prop("RedDuration", "xs:int", "5", "Unit: s"),
            prop("GreenDuration", "xs:int", "4", "Unit: s"),
            prop("YellowDuration", "xs:int", "2", "Unit: s"),
        ], "Duration of each light."),
    ]),
    submodel("urn:example:sm:status:001", "Status", "Dynamic data updated by the firmware at runtime.", [
        prop("CurrentLight", "xs:string", "Off", "Red, Green, Yellow or Off."),
        smc("Lamps", [
            prop("Red", "xs:boolean", "false"),
            prop("Yellow", "xs:boolean", "false"),
            prop("Green", "xs:boolean", "false"),
        ], "State of each lamp."),
        prop("CycleCount", "xs:long", "0", "Completed red-green-yellow cycles."),
        prop("TimeInState", "xs:double", "0", "Unit: s"),
        prop("Uptime", "xs:long", "0", "Unit: s"),
    ]),
]
env = {
    "assetAdministrationShells": [{
        "modelType": "AssetAdministrationShell",
        "id": "urn:example:aas:traffic-light:001",
        "idShort": "TrafficLight_AAS",
        "assetInformation": {"assetKind": "Instance", "globalAssetId": "urn:example:asset:traffic-light:001"},
        "submodels": [{"type": "ModelReference", "keys": [{"type": "Submodel", "value": s["id"]}]} for s in sms],
    }],
    "submodels": sms,
}
json.dump(env, open(sys.argv[1], "w"), indent=2, ensure_ascii=False)
open(sys.argv[1], "a").write("\n")
