// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "foundation/ConfigManager.h"

#include <QHash>
#include <QList>
#include <QString>
#include <QVariant>
#include <QVector>
#include <functional>

class QAbstractSpinBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QSpinBox;
class QTextEdit;
class QWidget;
class SwitchCheckBox;

namespace agt::uikit {

enum class SettingControlType {
    LineEdit,
    PasswordEdit,
    ComboBox,
    EditableComboBox,
    SpinBox,
    DoubleSpinBox,
    Switch,
    TextEdit,
    Custom,
};

struct SettingOption {
    const char *value = "";
    const char *zh = "";
    const char *en = "";
};

// Declarative single-source specification for one setting row.
struct SettingSpec {
    const char *key = "";
    const char *section = "";
    const char *group = "";
    SettingControlType controlType = SettingControlType::LineEdit;
    const char *objectName = "";
    const char *labelZh = "";
    const char *labelEn = "";
    const char *tooltipZh = "";
    const char *tooltipEn = "";
    const char *placeholderZh = "";
    const char *placeholderEn = "";
    const char *specialValueZh = "";
    const char *specialValueEn = "";
    const char *suffix = "";
    QVector<SettingOption> options;
    double minVal = 0.0;
    double maxVal = 0.0;
    double step = 1.0;
    int decimals = 1;
    std::function<QVariant(const AppConfig &)> appConfigReader;
    std::function<void(AppConfig &, const QVariant &)> appConfigWriter;
};

// Applies standard right-aligned C-locale numeric field formatting (96px wide, <= 36px high).
void configureNumberField(QAbstractSpinBox *box);

// Builds two short controls side-by-side inside a single balanced row (fits 500px min width).
QWidget *makePairRow(QLabel *leftLabel, QWidget *left, QLabel *rightLabel, QWidget *right);

// Binds declarative SettingSpecs to Qt widgets, handling bilingual labels/tooltips/placeholders/options
// and AppConfig <-> Widget synchronization.
class SettingFormBinder
{
public:
    struct BoundEntry {
        SettingSpec spec;
        QLabel *label = nullptr;
        QWidget *control = nullptr;
        QList<QWidget *> extraTooltipTargets;
    };

    // Instantiates the control widget (and optional label) directly from a SettingSpec.
    QWidget *createFromSpec(const SettingSpec &spec, QWidget *parent, QLabel **outLabel = nullptr);

    // Binds an already-constructed widget (e.g. inside a composite row) to its SettingSpec.
    void bindExisting(const SettingSpec &spec,
                      QLabel *label,
                      QWidget *control,
                      const QList<QWidget *> &extraTooltipTargets = {});

    // Retranslates all bound labels, switch captions, tooltips, placeholders, specialValueTexts & combo options.
    void applyLanguage(int lang);

    // Copies AppConfig values into all bound widgets that define appConfigReader (with QSignalBlocker).
    void loadFromConfig(const AppConfig &cfg);

    // Copies current widget values into AppConfig for all bound widgets that define appConfigWriter.
    void writeToConfig(AppConfig &cfg) const;

    [[nodiscard]] QString labelForKey(const QString &key, int lang) const;
    [[nodiscard]] QString optionTextForKey(const QString &key, const QString &optionValue, int lang) const;
    [[nodiscard]] QWidget *widgetForKey(const QString &key) const;
    [[nodiscard]] QLabel *labelWidgetForKey(const QString &key) const;
    [[nodiscard]] const QVector<BoundEntry> &entries() const { return m_entries; }

private:
    QVector<BoundEntry> m_entries;
    QHash<QString, int> m_indexByKey;
};

} // namespace agt::uikit
