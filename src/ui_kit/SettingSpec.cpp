// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "ui_kit/SettingSpec.h"

#include "ui_kit/CardGroup.h"
#include "ui_kit/I18nManager.h"
#include "ui_kit/SwitchCheckBox.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTextEdit>
#include <QWidget>

namespace agt::uikit {

void configureNumberField(QAbstractSpinBox *box)
{
    if (!box) return;
    box->setLocale(QLocale::c());
    box->setFixedWidth(96);
    box->setMaximumHeight(36);
    box->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
}

QWidget *makePairRow(QLabel *leftLabel, QWidget *left, QLabel *rightLabel, QWidget *right)
{
    auto *row = new QWidget;
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(24);
    for (QLabel *label : {leftLabel, rightLabel}) {
        if (label) label->setWordWrap(true);
    }
    layout->addWidget(cards::makeRow(leftLabel, left), 1);
    layout->addWidget(right ? cards::makeRow(rightLabel, right) : new QWidget, 1);
    return row;
}

QWidget *SettingFormBinder::createFromSpec(const SettingSpec &spec, QWidget *parent, QLabel **outLabel)
{
    QLabel *label = nullptr;
    const bool needsLabel = spec.controlType != SettingControlType::Switch
                            && spec.labelZh && spec.labelZh[0] != '\0';
    if (needsLabel) {
        label = new QLabel(parent);
    }

    QWidget *control = nullptr;
    switch (spec.controlType) {
    case SettingControlType::LineEdit:
    case SettingControlType::PasswordEdit: {
        auto *edit = new QLineEdit(parent);
        if (spec.controlType == SettingControlType::PasswordEdit) {
            edit->setEchoMode(QLineEdit::Password);
        }
        control = edit;
        break;
    }
    case SettingControlType::ComboBox:
    case SettingControlType::EditableComboBox: {
        auto *combo = new QComboBox(parent);
        if (spec.controlType == SettingControlType::EditableComboBox) {
            combo->setEditable(true);
            combo->setMinimumHeight(28);
            combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            combo->setMinimumWidth(100);
        } else {
            combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        }
        for (const auto &opt : spec.options) {
            combo->addItem(QString::fromUtf8(opt.zh), QString::fromUtf8(opt.value));
        }
        control = combo;
        break;
    }
    case SettingControlType::SpinBox: {
        auto *spin = new QSpinBox(parent);
        configureNumberField(spin);
        spin->setRange(int(spec.minVal), int(spec.maxVal));
        if (spec.step > 0.0) spin->setSingleStep(int(spec.step));
        if (spec.suffix && spec.suffix[0] != '\0') spin->setSuffix(QString::fromUtf8(spec.suffix));
        control = spin;
        break;
    }
    case SettingControlType::DoubleSpinBox: {
        auto *spin = new QDoubleSpinBox(parent);
        configureNumberField(spin);
        spin->setRange(spec.minVal, spec.maxVal);
        if (spec.step > 0.0) spin->setSingleStep(spec.step);
        spin->setDecimals(spec.decimals);
        control = spin;
        break;
    }
    case SettingControlType::Switch: {
        control = new SwitchCheckBox(parent);
        break;
    }
    case SettingControlType::TextEdit: {
        auto *edit = new QTextEdit(parent);
        control = edit;
        break;
    }
    case SettingControlType::Custom:
        break;
    }

    if (control && spec.objectName && spec.objectName[0] != '\0') {
        control->setObjectName(QString::fromLatin1(spec.objectName));
    }

    bindExisting(spec, label, control);
    if (outLabel) {
        *outLabel = label;
    }
    return control;
}

void SettingFormBinder::bindExisting(const SettingSpec &spec,
                                     QLabel *label,
                                     QWidget *control,
                                     const QList<QWidget *> &extraTooltipTargets)
{
    if (control && spec.objectName && spec.objectName[0] != '\0' && control->objectName().isEmpty()) {
        control->setObjectName(QString::fromLatin1(spec.objectName));
    }
    BoundEntry entry{spec, label, control, extraTooltipTargets};
    const QString key = QString::fromUtf8(spec.key ? spec.key : "");
    if (!key.isEmpty()) {
        m_indexByKey.insert(key, int(m_entries.size()));
    }
    m_entries.append(std::move(entry));
}

void SettingFormBinder::applyLanguage(int lang)
{
    for (auto &entry : m_entries) {
        const SettingSpec &spec = entry.spec;
        const bool hasLabel = (spec.labelZh && spec.labelZh[0] != '\0')
                              || (spec.labelEn && spec.labelEn[0] != '\0');
        const QString labelText = hasLabel ? I18nManager::text(lang, spec.labelZh, spec.labelEn) : QString();

        if (entry.label && hasLabel) {
            entry.label->setText(labelText);
        } else if (!entry.label && entry.control && hasLabel) {
            if (auto *btn = qobject_cast<QAbstractButton *>(entry.control)) {
                btn->setText(labelText);
            }
        }

        const bool hasTip = (spec.tooltipZh && spec.tooltipZh[0] != '\0')
                            || (spec.tooltipEn && spec.tooltipEn[0] != '\0');
        if (hasTip) {
            const QString tipText = I18nManager::text(lang, spec.tooltipZh, spec.tooltipEn);
            if (entry.label) entry.label->setToolTip(tipText);
            if (entry.control) entry.control->setToolTip(tipText);
            for (QWidget *extra : entry.extraTooltipTargets) {
                if (extra) extra->setToolTip(tipText);
            }
        }

        const bool hasPlaceholder = (spec.placeholderZh && spec.placeholderZh[0] != '\0')
                                    || (spec.placeholderEn && spec.placeholderEn[0] != '\0');
        if (hasPlaceholder && entry.control) {
            const QString ph = I18nManager::text(lang, spec.placeholderZh, spec.placeholderEn);
            if (auto *edit = qobject_cast<QLineEdit *>(entry.control)) {
                edit->setPlaceholderText(ph);
            } else if (auto *combo = qobject_cast<QComboBox *>(entry.control); combo && combo->lineEdit()) {
                combo->lineEdit()->setPlaceholderText(ph);
            }
        }

        const bool hasSpecial = (spec.specialValueZh && spec.specialValueZh[0] != '\0')
                                || (spec.specialValueEn && spec.specialValueEn[0] != '\0');
        if (hasSpecial && entry.control) {
            if (auto *spin = qobject_cast<QSpinBox *>(entry.control)) {
                spin->setSpecialValueText(I18nManager::text(lang, spec.specialValueZh, spec.specialValueEn));
            }
        }

        if (!spec.options.isEmpty() && entry.control) {
            if (auto *combo = qobject_cast<QComboBox *>(entry.control)) {
                const QSignalBlocker quiet(combo);
                const QString typed = combo->isEditable() ? combo->currentText() : QString();
                const int n = qMin(combo->count(), int(spec.options.size()));
                for (int i = 0; i < n; ++i) {
                    combo->setItemText(i, I18nManager::text(lang, spec.options[i].zh, spec.options[i].en));
                }
                if (combo->isEditable() && combo->currentText() != typed) {
                    combo->setEditText(typed);
                }
            }
        }
    }
}

void SettingFormBinder::loadFromConfig(const AppConfig &cfg)
{
    for (auto &entry : m_entries) {
        if (!entry.control || !entry.spec.appConfigReader) continue;
        const QVariant value = entry.spec.appConfigReader(cfg);
        const QSignalBlocker quiet(entry.control);
        if (auto *edit = qobject_cast<QLineEdit *>(entry.control)) {
            edit->setText(value.toString());
        } else if (auto *textEdit = qobject_cast<QTextEdit *>(entry.control)) {
            textEdit->setText(value.toString());
        } else if (auto *spin = qobject_cast<QSpinBox *>(entry.control)) {
            spin->setValue(qBound(spin->minimum(), value.toInt(), spin->maximum()));
        } else if (auto *dspin = qobject_cast<QDoubleSpinBox *>(entry.control)) {
            dspin->setValue(qBound(dspin->minimum(), value.toDouble(), dspin->maximum()));
        } else if (auto *check = qobject_cast<QCheckBox *>(entry.control)) {
            check->setChecked(value.toBool());
        } else if (auto *combo = qobject_cast<QComboBox *>(entry.control)) {
            if (combo->isEditable()) {
                combo->setCurrentText(value.toString());
            } else {
                const int idx = combo->findData(value);
                if (idx >= 0) combo->setCurrentIndex(idx);
                else if (combo->count() > 0) combo->setCurrentIndex(0);
            }
        }
    }
}

void SettingFormBinder::writeToConfig(AppConfig &cfg) const
{
    for (const auto &entry : m_entries) {
        if (!entry.control || !entry.spec.appConfigWriter) continue;
        QVariant value;
        if (auto *edit = qobject_cast<const QLineEdit *>(entry.control)) {
            value = edit->text();
        } else if (auto *textEdit = qobject_cast<const QTextEdit *>(entry.control)) {
            value = textEdit->toPlainText();
        } else if (auto *spin = qobject_cast<const QSpinBox *>(entry.control)) {
            value = spin->value();
        } else if (auto *dspin = qobject_cast<const QDoubleSpinBox *>(entry.control)) {
            value = dspin->value();
        } else if (auto *check = qobject_cast<const QCheckBox *>(entry.control)) {
            value = check->isChecked();
        } else if (auto *combo = qobject_cast<const QComboBox *>(entry.control)) {
            value = combo->isEditable() ? QVariant(combo->currentText()) : combo->currentData();
        }
        entry.spec.appConfigWriter(cfg, value);
    }
}

QString SettingFormBinder::labelForKey(const QString &key, int lang) const
{
    const auto it = m_indexByKey.constFind(key);
    if (it == m_indexByKey.constEnd()) return {};
    const SettingSpec &spec = m_entries[it.value()].spec;
    return I18nManager::text(lang, spec.labelZh, spec.labelEn);
}

QString SettingFormBinder::optionTextForKey(const QString &key, const QString &optionValue, int lang) const
{
    const auto it = m_indexByKey.constFind(key);
    if (it == m_indexByKey.constEnd()) return {};
    const SettingSpec &spec = m_entries[it.value()].spec;
    for (const auto &opt : spec.options) {
        if (optionValue == QLatin1String(opt.value)) {
            return I18nManager::text(lang, opt.zh, opt.en);
        }
    }
    return {};
}

QWidget *SettingFormBinder::widgetForKey(const QString &key) const
{
    const auto it = m_indexByKey.constFind(key);
    return it == m_indexByKey.constEnd() ? nullptr : m_entries[it.value()].control;
}

QLabel *SettingFormBinder::labelWidgetForKey(const QString &key) const
{
    const auto it = m_indexByKey.constFind(key);
    return it == m_indexByKey.constEnd() ? nullptr : m_entries[it.value()].label;
}

} // namespace agt::uikit
