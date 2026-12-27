module.exports = [
  {
    "type": "heading",
    "defaultValue": "Floral Watchface"
  },
  {
    "type": "text",
    "defaultValue": "Non-overlapping procedural floral patterns inspired by MIT Media Lab."
  },
  {
    "type": "section",
    "items": [
      {
        "type": "heading",
        "defaultValue": "Botanical Style"
      },
      {
        "type": "radiogroup",
        "messageKey": "Preset",
        "label": "Flower Preset",
        "defaultValue": "1",
        "options": [
          {
            "label": "Coral Blossom",
            "value": "1"
          },
          {
            "label": "Golden Daisy",
            "value": "2"
          },
          {
            "label": "Pink Peony",
            "value": "3"
          }
        ]
      }
    ]
  },
  {
    "type": "section",
    "items": [
      {
        "type": "heading",
        "defaultValue": "Display Mode"
      },
      {
        "type": "radiogroup",
        "messageKey": "DisplayMode",
        "label": "Time Style",
        "defaultValue": "0",
        "options": [
          {
            "label": "Floral Digits",
            "value": "0"
          },
          {
            "label": "Full Pattern + Medallion",
            "value": "2"
          }
        ]
      }
    ]
  },
  {
    "type": "section",
    "items": [
      {
        "type": "heading",
        "defaultValue": "Interaction"
      },
      {
        "type": "toggle",
        "messageKey": "TapToSwitch",
        "label": "Wrist Tap to Switch Style",
        "description": "Shake or tap your wrist to cycle flower presets and refresh the pattern seed. Turn off to save battery.",
        "defaultValue": true
      }
    ]
  },
  {
    "type": "submit",
    "defaultValue": "Save Settings"
  }
];
