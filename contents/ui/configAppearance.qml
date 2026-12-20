/*
 * SPDX-FileCopyrightText: 2026 pirkov
 *
 * SPDX-License-Identifier: MIT
 */
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls as QQC2
import QtQuick.Layouts

import org.kde.kcmutils as KCM
import org.kde.kirigami as Kirigami

// SimpleKCM is what a Plasma 6 config page is supposed to be rooted in: the
// dialog sets `title` on it, and it brings its own scrolling and padding.
KCM.SimpleKCM {
    id: root

    readonly property color swatchBorderColor: Kirigami.ColorUtils.linearInterpolation(
        Kirigami.Theme.backgroundColor, Kirigami.Theme.textColor, Kirigami.Theme.frameContrast)

    property alias cfg_showIcon: showIconCheckBox.checked
    property alias cfg_showTrackInfo: showTrackInfoCheckBox.checked
    property alias cfg_placeholderText: placeholderField.text
    property alias cfg_showNoteDuringPauses: showNoteDuringPausesCheckBox.checked
    property alias cfg_maxCharacters: maxCharactersField.value
    property alias cfg_attributionLayout: attributionLayoutBox.currentIndex
    property alias cfg_wordStyle: wordStyleBox.currentIndex
    property alias cfg_fadeTransition: fadeTransitionCheckBox.checked
    property alias cfg_textAlignment: textAlignmentBox.currentIndex
    property alias cfg_customHighlightColor: customHighlightColorField.text
    property alias cfg_showBackingVocals: showBackingVocalsCheckBox.checked
    property alias cfg_popupBlurBackground: popupBlurBackgroundCheckBox.checked
    property alias cfg_popupRoundedCorners: popupRoundedCornersCheckBox.checked
    property alias cfg_panelFontFamily: panelFontField.text
    property alias cfg_panelFontScale: panelFontScaleSpinBox.value

    Kirigami.FormLayout {

        Kirigami.Separator {
            Kirigami.FormData.isSection: true
            Kirigami.FormData.label: i18n("Preview")
        }

        Rectangle {
            id: previewCard
            Kirigami.FormData.label: i18n("Live preview:")
            Layout.fillWidth: true
            Layout.maximumWidth: Kirigami.Units.gridUnit * 24
            implicitHeight: previewCol.implicitHeight + Kirigami.Units.smallSpacing * 4
            radius: Kirigami.Units.smallSpacing
            color: Qt.rgba(Kirigami.Theme.textColor.r, Kirigami.Theme.textColor.g, Kirigami.Theme.textColor.b, 0.05)
            border.width: 1
            border.color: root.swatchBorderColor

            property int demoWordIndex: 0
            property real demoProgress: 0.0
            readonly property var demoWords: ["Never", "gonna", "give", "you", "up"]
            readonly property color effectiveAccent: {
                const c = customHighlightColorField.text.trim();
                if (/^#(?:[0-9a-fA-F]{3}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/.test(c)) {
                    return c;
                }
                return Kirigami.Theme.highlightColor;
            }
            readonly property string effectiveAccentHex: {
                const c = effectiveAccent;
                const r = Math.round(c.r * 255).toString(16).padStart(2, '0');
                const g = Math.round(c.g * 255).toString(16).padStart(2, '0');
                const b = Math.round(c.b * 255).toString(16).padStart(2, '0');
                return "#" + r + g + b;
            }
            readonly property string textHex: {
                const c = Kirigami.Theme.textColor;
                const r = Math.round(c.r * 255).toString(16).padStart(2, '0');
                const g = Math.round(c.g * 255).toString(16).padStart(2, '0');
                const b = Math.round(c.b * 255).toString(16).padStart(2, '0');
                return "#" + r + g + b;
            }
            readonly property string dimHex: {
                const c = Kirigami.Theme.disabledTextColor;
                const r = Math.round(c.r * 255).toString(16).padStart(2, '0');
                const g = Math.round(c.g * 255).toString(16).padStart(2, '0');
                const b = Math.round(c.b * 255).toString(16).padStart(2, '0');
                return "#" + r + g + b;
            }

            Timer {
                interval: 80
                repeat: true
                running: root.visible
                onTriggered: {
                    previewCard.demoProgress += 0.12;
                    if (previewCard.demoProgress >= 1.0) {
                        previewCard.demoProgress = 0.0;
                        previewCard.demoWordIndex = (previewCard.demoWordIndex + 1) % previewCard.demoWords.length;
                    }
                }
            }

            ColumnLayout {
                id: previewCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.margins: Kirigami.Units.smallSpacing * 2
                spacing: 2

                Item {
                    Layout.fillWidth: true
                    implicitHeight: previewBaseLabel.implicitHeight

                    QQC2.Label {
                        id: previewBaseLabel
                        visible: wordStyleBox.currentIndex !== 5
                        anchors.fill: parent
                        horizontalAlignment: textAlignmentBox.currentIndex === 1 ? Text.AlignLeft : Text.AlignHCenter
                        textFormat: Text.StyledText
                        text: {
                            const style = wordStyleBox.currentIndex;
                            const words = previewCard.demoWords;
                            const idx = previewCard.demoWordIndex;
                            if (style === 4) {
                                const sung = words.slice(0, idx + 1).join(" ");
                                const rest = words.slice(idx + 1).join(" ");
                                return "<font color=\"" + previewCard.textHex + "\">" + sung + "</font>"
                                    + (rest.length > 0 ? " <font color=\"" + previewCard.dimHex + "\">" + rest + "</font>" : "");
                            }
                            const out = [];
                            for (let i = 0; i < words.length; ++i) {
                                if (i === idx && style !== 3) {
                                    if (style === 0) out.push("<u>" + words[i] + "</u>");
                                    else if (style === 1) out.push("<b>" + words[i] + "</b>");
                                    else if (style === 2) out.push("<font color=\"" + previewCard.effectiveAccentHex + "\">" + words[i] + "</font>");
                                    else out.push(words[i]);
                                } else {
                                    out.push(words[i]);
                                }
                            }
                            return out.join(" ");
                        }
                    }

                    Item {
                        visible: wordStyleBox.currentIndex === 5
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        x: textAlignmentBox.currentIndex === 1
                            ? 0
                            : Math.max(0, Math.round((parent.width - previewSmoothBase.implicitWidth) / 2))
                        width: previewSmoothBase.implicitWidth

                        QQC2.Label {
                            id: previewSmoothBase
                            x: 0
                            y: 0
                            height: parent.height
                            verticalAlignment: Text.AlignVCenter
                            text: previewCard.demoWords.join(" ")
                            textFormat: Text.PlainText
                            color: Kirigami.Theme.disabledTextColor
                        }

                        Item {
                            x: 0
                            y: 0
                            height: parent.height
                            width: Math.min(previewSmoothBase.implicitWidth,
                                previewPrefixMetrics.advanceWidth + previewActiveMetrics.advanceWidth * previewCard.demoProgress)
                            clip: true

                            QQC2.Label {
                                x: 0
                                y: 0
                                width: previewSmoothBase.implicitWidth
                                height: parent.height
                                verticalAlignment: Text.AlignVCenter
                                text: previewCard.demoWords.join(" ")
                                textFormat: Text.PlainText
                                color: Kirigami.Theme.textColor
                            }
                        }
                    }

                    TextMetrics {
                        id: previewSweepMetrics
                        font: previewBaseLabel.font
                        text: previewCard.demoWords.join(" ")
                    }
                    TextMetrics {
                        id: previewPrefixMetrics
                        font: previewBaseLabel.font
                        text: previewCard.demoWordIndex > 0
                            ? (previewCard.demoWords.slice(0, previewCard.demoWordIndex).join(" ") + " ")
                            : ""
                    }
                    TextMetrics {
                        id: previewActiveMetrics
                        font: previewBaseLabel.font
                        text: previewCard.demoWords[previewCard.demoWordIndex]
                    }
                }

                QQC2.Label {
                    Layout.fillWidth: true
                    visible: showBackingVocalsCheckBox.checked
                    horizontalAlignment: textAlignmentBox.currentIndex === 1 ? Text.AlignLeft : Text.AlignHCenter
                    font: Kirigami.Theme.smallFont
                    color: Kirigami.Theme.disabledTextColor
                    text: "(Never gonna give)"
                }
            }
        }

        Kirigami.Separator {
            Kirigami.FormData.isSection: true
            Kirigami.FormData.label: i18n("Text & Layout")
        }

        QQC2.ComboBox {
            id: textAlignmentBox

            Kirigami.FormData.label: i18n("Alignment:")
            model: [i18n("Center"), i18n("Left")]
        }

        RowLayout {
            Kirigami.FormData.label: i18n("Panel font:")
            spacing: Kirigami.Units.smallSpacing

            QQC2.TextField {
                id: panelFontField
                placeholderText: i18n("System default (e.g. Inter, Noto Sans)")
                Layout.preferredWidth: Kirigami.Units.gridUnit * 15
            }

            QQC2.Button {
                text: i18n("Reset")
                icon.name: "edit-clear"
                enabled: panelFontField.text.length > 0
                onClicked: panelFontField.text = ""
            }
        }

        QQC2.SpinBox {
            id: panelFontScaleSpinBox
            Kirigami.FormData.label: i18n("Font scale:")
            from: 80
            to: 160
            stepSize: 5
            textFromValue: function (value) {
                return value + "%";
            }
            valueFromText: function (text) {
                const parsed = parseInt(text);
                return isNaN(parsed) ? 100 : parsed;
            }
        }

        QQC2.SpinBox {
            id: maxCharactersField

            Kirigami.FormData.label: i18n("Maximum length:")
            from: 0
            to: 500
            stepSize: 5
            textFromValue: function (value) {
                return value === 0 ? i18n("no limit") : value + " " + i18n("characters");
            }
            valueFromText: function (text) {
                const parsed = parseInt(text);
                return isNaN(parsed) ? 0 : parsed;
            }
        }

        QQC2.CheckBox {
            id: fadeTransitionCheckBox

            Kirigami.FormData.label: i18n("Transitions:")
            text: i18n("Smooth fade animation between lines")
        }

        QQC2.ComboBox {
            id: attributionLayoutBox

            Kirigami.FormData.label: i18n("Credit layout:")
            model: [i18n("Right of lyrics"), i18n("Below lyrics")]
        }

        Kirigami.Separator {
            Kirigami.FormData.isSection: true
            Kirigami.FormData.label: i18n("Karaoke & Highlighting")
        }

        QQC2.ComboBox {
            id: wordStyleBox

            Kirigami.FormData.label: i18n("Sung word:")
            model: [
                i18n("Underlined"),
                i18n("Bold"),
                i18n("Highlight color"),
                i18n("None"),
                i18n("Sung words become white"),
                i18n("Smooth karaoke fill")
            ]
        }

        RowLayout {
            visible: wordStyleBox.currentIndex === 2
            Kirigami.FormData.label: i18n("Highlight color:")
            spacing: Kirigami.Units.smallSpacing

            Rectangle {
                id: colorPreview
                implicitWidth: Kirigami.Units.gridUnit * 1.5
                implicitHeight: Kirigami.Units.gridUnit * 1.5
                radius: Kirigami.Units.smallSpacing / 2
                border.width: 1
                border.color: root.swatchBorderColor
                color: {
                    const c = customHighlightColorField.text.trim();
                    if (/^#(?:[0-9a-fA-F]{3}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/.test(c)) {
                        return c;
                    }
                    return Kirigami.Theme.highlightColor;
                }
            }

            QQC2.TextField {
                id: customHighlightColorField
                placeholderText: i18n("System accent (empty) or #RRGGBB")
                Layout.preferredWidth: Kirigami.Units.gridUnit * 14
            }

            QQC2.Button {
                text: i18n("Reset")
                icon.name: "edit-clear"
                enabled: customHighlightColorField.text.length > 0
                onClicked: {
                    customHighlightColorField.text = "";
                }
            }
        }

        RowLayout {
            visible: wordStyleBox.currentIndex === 2
            Kirigami.FormData.label: i18n("Color presets:")
            spacing: Kirigami.Units.smallSpacing

            Repeater {
                model: [
                    { name: i18n("Spotify Green"), color: "#1ed760" },
                    { name: i18n("Cyan"), color: "#00d4ff" },
                    { name: i18n("Purple"), color: "#b342f5" },
                    { name: i18n("Yellow"), color: "#ffd600" },
                    { name: i18n("Coral"), color: "#ff4d4d" },
                    { name: i18n("White"), color: "#ffffff" }
                ]
                delegate: QQC2.Button {
                    id: presetButton
                    required property var modelData

                    implicitWidth: Kirigami.Units.gridUnit * 2
                    implicitHeight: Kirigami.Units.gridUnit * 2

                    QQC2.ToolTip.visible: hovered
                    QQC2.ToolTip.text: modelData.name + " (" + modelData.color + ")"

                    contentItem: Rectangle {
                        anchors.centerIn: parent
                        width: Kirigami.Units.gridUnit * 1.2
                        height: Kirigami.Units.gridUnit * 1.2
                        radius: width / 2
                        color: presetButton.modelData.color
                        border.width: 1
                        border.color: root.swatchBorderColor
                    }

                    onClicked: {
                        customHighlightColorField.text = modelData.color;
                        wordStyleBox.currentIndex = 2;
                    }
                }
            }
        }

        QQC2.CheckBox {
            id: showBackingVocalsCheckBox

            Kirigami.FormData.label: i18n("Backing vocals:")
            text: i18n("Show backing vocals in parentheses")
            QQC2.ToolTip.visible: hovered
            QQC2.ToolTip.text: i18n("Show backing vocals with synchronized highlighting.")
        }

        Kirigami.Separator {
            Kirigami.FormData.isSection: true
            Kirigami.FormData.label: i18n("Panel & Pauses")
        }

        QQC2.CheckBox {
            id: showIconCheckBox

            Kirigami.FormData.label: i18n("Icon:")
            text: i18n("Show a note next to the lyrics")
        }

        QQC2.CheckBox {
            id: showNoteDuringPausesCheckBox

            Kirigami.FormData.label: i18n("Pauses & intros:")
            text: i18n("Show note symbol during intros and pauses")
            QQC2.ToolTip.visible: hovered
            QQC2.ToolTip.text: i18n("Display musical note symbol on the panel during track intros and instrumental pauses.")
        }

        QQC2.TextField {
            id: placeholderField

            Kirigami.FormData.label: i18n("No lyrics text:")
            placeholderText: "♪"
            Layout.fillWidth: true
        }

        QQC2.CheckBox {
            id: showTrackInfoCheckBox

            Kirigami.FormData.label: i18n("Tooltip:")
            text: i18n("Show the current track in the tooltip")
        }

        Kirigami.Separator {
            Kirigami.FormData.isSection: true
            Kirigami.FormData.label: i18n("Popup")
        }

        QQC2.CheckBox {
            id: popupBlurBackgroundCheckBox

            Kirigami.FormData.label: i18n("Background:")
            text: i18n("Blurred album art glow behind player card")
        }

        QQC2.CheckBox {
            id: popupRoundedCornersCheckBox

            Kirigami.FormData.label: i18n("Album cover:")
            text: i18n("Rounded corners on album cover")
        }
    }
}
