const state = {
  statusSocket: null,
  toastTimer: null,
  commandBusy: false,
  commandWaiting: false,
  previewFocusTimers: {},
  reportContext: null,
};

const REPORT_DEVICE_FORM_URL = "https://solar2mqtt-reportdevice.softwarecrash.de/";

function byId(id) {
  return document.getElementById(id);
}

function setText(id, value) {
  const node = byId(id);
  if (node) {
    node.textContent = value ?? "-";
  }
}

function setMeterLabel(name, value) {
  setText(`meter${name}Label`, value);
}

function hasAny(ids) {
  return ids.some((id) => byId(id));
}

function formatValue(value, suffix = "") {
  if (value === null || value === undefined || value === "") {
    return "-";
  }
  return `${value}${suffix}`;
}

function firstPresentValue(values) {
  for (const value of values) {
    if (isDataValuePresent(value)) {
      return value;
    }
  }
  return "";
}

function appendQueryValue(params, key, value) {
  if (!isDataValuePresent(value)) {
    return;
  }

  const text = String(value).trim();
  if (!text) {
    return;
  }

  params.set(key, text);
}

function getDeviceDetectedModel(data = {}) {
  return firstPresentValue([
    pickDataValue(data, ["Device_Model"], ["DeviceData"]),
    pickDataValue(state.reportContext, ["Device_Model"], ["DeviceData"]),
  ]);
}

function getDeviceFirmwareVersion(data = {}) {
  return firstPresentValue([
    pickDataValue(data, ["Device_Firmware_Version", "Firmware_Version"], ["DeviceData"]),
    data?.RawData?.QSVFW2,
    data?.RawData?.QVFW,
    data?.RawData?.QVFW2,
    pickDataValue(state.reportContext, ["Device_Firmware_Version", "Firmware_Version"], ["DeviceData"]),
    state.reportContext?.RawData?.QSVFW2,
    state.reportContext?.RawData?.QVFW,
    state.reportContext?.RawData?.QVFW2,
  ]);
}

function showNotice(message, isError = false) {
  if (state.commandWaiting) {
    message = "Command sent. Waiting for answer...";
    isError = false;
  }
  const toast = byId("toast");
  const toastIcon = byId("toast-icon");
  const toastMessage = byId("toast-msg");

  if (toast && toastMessage) {
    toastMessage.textContent = message;
    if (toastIcon) {
      toastIcon.textContent = isError ? "!" : "OK";
    }
    toast.style.borderColor = isError ? "var(--ea-warning)" : "var(--ea-primary)";
    toast.classList.add("show");
    if (state.toastTimer) {
      window.clearTimeout(state.toastTimer);
    }
    state.toastTimer = state.commandWaiting ? null : window.setTimeout(() => {
      toast.classList.remove("show");
    }, 2800);
  }

  const noticeNodes = document.querySelectorAll("[data-notice]");
  if (!noticeNodes.length) {
    if (!toast) {
      window.alert(message);
    }
    return;
  }

  noticeNodes.forEach((node) => {
    node.hidden = false;
    node.textContent = message;
    node.dataset.state = isError ? "error" : "ok";
  });
}

function clearNotice() {
  if (state.commandWaiting) return;
  const toast = byId("toast");
  if (toast) {
    toast.classList.remove("show");
  }

  document.querySelectorAll("[data-notice]").forEach((node) => {
    node.hidden = true;
    node.textContent = "";
    node.dataset.state = "";
  });
}

function fillForm(formId, values) {
  const form = byId(formId);
  if (!form || !values) {
    return;
  }

  Object.entries(values).forEach(([key, value]) => {
    const field = form.elements.namedItem(key);
    if (field) {
      if (field instanceof RadioNodeList) {
        field.value = value ?? "";
      } else if (field.type === "checkbox") {
        field.checked = value === true || value === 1 || value === "1";
      } else {
        field.value = value ?? "";
      }
    }
  });
}

function syncRangeValue(inputId, outputId) {
  const input = byId(inputId);
  const output = byId(outputId);
  if (!input || !output) {
    return;
  }

  output.textContent = input.value ?? "-";
}

const OVERVIEW_GROUPS = [
  {
    title: "Solar",
    fields: [
      { label: "V", keys: ["PV_Input_Voltage", "PV1_Input_Voltage"], unit: "V", decimals: 1 },
      { label: "A", keys: ["PV1_Input_Current"], unit: "A", decimals: 1 },
      { label: "W", solarChannel: 1, unit: "W", decimals: 0 },
    ],
  },
  {
    title: "Solar 2",
    fields: [
      { label: "V", keys: ["PV2_Input_Voltage"], unit: "V", decimals: 1 },
      { label: "A", keys: ["PV2_Input_Current"], unit: "A", decimals: 1 },
      { label: "W", solarChannel: 2, unit: "W", decimals: 0 },
    ],
  },
  {
    title: "Grid L1",
    fields: [
      { label: "V", keys: ["AC_In_Voltage_L1", "AC_In_Voltage"], unit: "V", decimals: 1 },
      { label: "A", keys: ["AC_In_Current_L1"], unit: "A", decimals: 1 },
      { label: "W", keys: ["AC_In_Watt_L1"], unit: "W", decimals: 0 },
      { label: "Hz", keys: ["AC_In_Frequency_L1", "AC_In_Frequency"], unit: "Hz", decimals: 1 },
    ],
  },
  {
    title: "Grid L2",
    fields: [
      { label: "V", keys: ["AC_In_Voltage_L2"], unit: "V", decimals: 1 },
      { label: "A", keys: ["AC_In_Current_L2"], unit: "A", decimals: 1 },
      { label: "W", keys: ["AC_In_Watt_L2"], unit: "W", decimals: 0 },
      { label: "Hz", keys: ["AC_In_Frequency_L2"], unit: "Hz", decimals: 1 },
    ],
  },
  {
    title: "Grid L3",
    fields: [
      { label: "V", keys: ["AC_In_Voltage_L3"], unit: "V", decimals: 1 },
      { label: "A", keys: ["AC_In_Current_L3"], unit: "A", decimals: 1 },
      { label: "W", keys: ["AC_In_Watt_L3"], unit: "W", decimals: 0 },
    ],
  },
  {
    title: "AC Out L1",
    fields: [
      { label: "V", keys: ["AC_Out_Voltage_L1", "AC_Out_Voltage", "AC_Output_Voltage"], unit: "V", decimals: 1 },
      { label: "Hz", keys: ["AC_Out_Frequency_L1", "AC_Out_Frequency", "AC_Output_Frequency"], unit: "Hz", decimals: 1 },
      { label: "W", keys: ["AC_Out_Watt_L1", "AC_Out_Watt", "AC_Output_Power", "Output_Power"], unit: "W", decimals: 0 },
      { label: "VA", keys: ["AC_Out_VA_L1", "AC_Out_VA"], unit: "VA", decimals: 0 },
      { label: "%", keys: ["AC_Out_Percent_L1", "AC_Out_Percent", "Output_Load_Percent"], unit: "%", decimals: 0 },
      { label: "A", keys: ["AC_Out_Current_L1", "AC_Output_Current", "Output_Current"], unit: "A", decimals: 1 },
    ],
  },
  {
    title: "AC Out L2",
    fields: [
      { label: "V", keys: ["AC_Out_Voltage_L2"], unit: "V", decimals: 1 },
      { label: "Hz", keys: ["AC_Out_Frequency_L2"], unit: "Hz", decimals: 1 },
      { label: "W", keys: ["AC_Out_Watt_L2"], unit: "W", decimals: 0 },
      { label: "VA", keys: ["AC_Out_VA_L2"], unit: "VA", decimals: 0 },
      { label: "%", keys: ["AC_Out_Percent_L2"], unit: "%", decimals: 0 },
      { label: "A", keys: ["AC_Out_Current_L2"], unit: "A", decimals: 1 },
    ],
  },
  {
    title: "AC Out L3",
    fields: [
      { label: "V", keys: ["AC_Out_Voltage_L3"], unit: "V", decimals: 1 },
      { label: "W", keys: ["AC_Out_Watt_L3"], unit: "W", decimals: 0 },
      { label: "VA", keys: ["AC_Out_VA_L3"], unit: "VA", decimals: 0 },
      { label: "%", keys: ["AC_Out_Percent_L3"], unit: "%", decimals: 0 },
      { label: "A", keys: ["AC_Out_Current_L3"], unit: "A", decimals: 1 },
    ],
  },
  {
    title: "Battery",
    fields: [
      { label: "V", keys: ["Battery_Voltage", "Positive_Battery_Voltage"], unit: "V", decimals: 1 },
      { label: "A", keys: ["Battery_Load"], unit: "A", decimals: 1 },
      { label: "%", keys: ["Battery_Percent"], unit: "%", decimals: 0 },
    ],
  },
  {
    title: "Temperature",
    fields: [
      { label: "Inv", keys: ["Inverter_Temperature", "Inverter_Bus_Temperature"], unit: "C", decimals: 0 },
      { label: "Bat", keys: ["Battery_Temperature"], unit: "C", decimals: 0 },
      { label: "Trf", keys: ["Transformer_Temperature"], unit: "C", decimals: 0 },
    ],
  },
  {
    title: "Inverter",
    fields: [
      { label: "Mode", keys: ["Inverter_Operation_Mode"], numeric: false },
      { label: "Charge", keys: ["Inverter_Charge_State"], numeric: false },
    ],
  },
];

function isDataValuePresent(value) {
  if (value === null || value === undefined) {
    return false;
  }

  if (typeof value === "string") {
    const trimmed = value.trim();
    if (!trimmed) {
      return false;
    }

    const lowered = trimmed.toLowerCase();
    return lowered !== "null" && lowered !== "undefined" && lowered !== "nan" && lowered !== "-";
  }

  return true;
}

function parseNumber(value) {
  if (!isDataValuePresent(value)) {
    return null;
  }

  const number = Number(value);
  return Number.isFinite(number) ? number : null;
}

function formatNumber(value, decimals = 0) {
  const number = parseNumber(value);
  if (number === null) {
    return null;
  }

  if (decimals <= 0) {
    return String(Math.round(number));
  }

  return number
    .toFixed(decimals)
    .replace(/\.0+$/, "")
    .replace(/(\.\d*?[1-9])0+$/, "$1");
}

function formatReading(value, unit = "", decimals = 0) {
  if (!isDataValuePresent(value)) {
    return null;
  }

  const numericText = formatNumber(value, decimals);
  const text = numericText !== null ? numericText : String(value).trim();
  return unit ? `${text} ${unit}` : text;
}

function formatCompactReading(value, unit = "", decimals = 0) {
  if (!isDataValuePresent(value)) {
    return null;
  }

  const numericText = formatNumber(value, decimals);
  const text = numericText !== null ? numericText : String(value).trim();
  return unit ? `${text}${unit}` : text;
}

function formatSignedReading(value, unit = "", decimals = 0, compact = false) {
  const number = parseNumber(value);
  if (number === null) {
    return null;
  }

  const absText = compact
    ? formatCompactReading(Math.abs(number), unit, decimals)
    : formatReading(Math.abs(number), unit, decimals);
  if (!absText) {
    return null;
  }

  return `${number >= 0 ? "+" : "-"}${absText}`;
}

function pickDataValue(data, keys, sections = ["LiveData", "DeviceData", "EspData", "Status"]) {
  const keyList = Array.isArray(keys) ? keys : [keys];

  for (const sectionName of sections) {
    const section = data?.[sectionName];
    if (!section || typeof section !== "object") {
      continue;
    }

    for (const key of keyList) {
      const value = section[key];
      if (isDataValuePresent(value)) {
        return value;
      }
    }
  }

  return null;
}

function pickDataNumber(data, keys, sections) {
  return parseNumber(pickDataValue(data, keys, sections));
}

function clampPercent(value) {
  const number = parseNumber(value);
  if (number === null) {
    return null;
  }

  return Math.max(0, Math.min(100, number));
}

function ratioToPercent(current, maximum) {
  const currentNumber = parseNumber(current);
  const maximumNumber = parseNumber(maximum);
  if (currentNumber === null || maximumNumber === null || maximumNumber <= 0) {
    return null;
  }

  return clampPercent((currentNumber / maximumNumber) * 100);
}

function joinMeta(parts) {
  return parts.filter(Boolean).join(" | ");
}

function getSolarChannelInfo(data, channel = 1) {
  const isSecond = channel === 2;
  const voltage = pickDataNumber(data, isSecond ? ["PV2_Input_Voltage"] : ["PV_Input_Voltage", "PV1_Input_Voltage"], ["LiveData"]);
  const current = pickDataNumber(data, isSecond ? ["PV2_Input_Current"] : ["PV1_Input_Current"], ["LiveData"]);
  const measuredPower = pickDataNumber(
    data,
    isSecond ? ["PV2_Input_Power", "PV2_Charging_Power"] : ["PV_Input_Power", "PV1_Input_Power", "PV_Charging_Power"],
    ["LiveData"]
  );
  const computedPower =
    voltage !== null && current !== null
      ? Math.round(voltage * current)
      : null;

  let power = measuredPower;
  if ((power === null || (power === 0 && computedPower !== null && computedPower > 0)) && computedPower !== null) {
    power = computedPower;
  }

  return {
    voltage,
    current,
    power,
    hasData: voltage !== null || current !== null || power !== null,
  };
}

function solarMetaText(data) {
  const solar1 = getSolarChannelInfo(data, 1);
  const solar2 = getSolarChannelInfo(data, 2);
  const hasSecondTracker = solar2.hasData;
  const solar1Meta = [
    formatCompactReading(solar1.voltage, "V", 1),
    formatCompactReading(solar1.current, "A", 1),
  ].filter(Boolean).join(" ");
  const solar2Meta = [
    formatCompactReading(solar2.voltage, "V", 1),
    formatCompactReading(solar2.current, "A", 1),
  ].filter(Boolean).join(" ");

  if (hasSecondTracker) {
    return [solar1Meta ? `S1:${solar1Meta}` : null, solar2Meta ? `S2:${solar2Meta}` : null]
      .filter(Boolean)
      .join("  ");
  }

  return solar1Meta;
}

function normalizeOverviewLabel(field) {
  const label = typeof field.label === "string" ? field.label.trim() : "";
  const unit = typeof field.unit === "string" ? field.unit.trim() : "";

  if (!label) {
    return "";
  }

  if (unit && label.toLowerCase() === unit.toLowerCase()) {
    return "";
  }

  return label;
}

function totalSolarPower(data) {
  const totalPower = pickDataNumber(data, ["PV_Total_Input_Power", "PV_Input_Power", "PV_Charging_Power", "SCC_Charge_Power"], ["LiveData"]);
  if (totalPower !== null) {
    return totalPower;
  }

  const pv1Power = pickDataNumber(data, ["PV1_Input_Power"], ["LiveData"]);
  const pv2Power = getSolarChannelInfo(data, 2).power;

  if (pv1Power !== null && pv2Power !== null) {
    return pv1Power + pv2Power;
  }

  if (pv1Power !== null) {
    return pv1Power;
  }

  if (pv2Power !== null) {
    return pv2Power;
  }

  return getSolarChannelInfo(data, 1).power;
}

function setMeter(name, valueText, percent, metaText) {
  const card = byId(`meter${name}Card`);
  const valueNode = byId(`meter${name}Value`);
  const barNode = byId(`meter${name}Bar`);
  const metaNode = byId(`meter${name}Meta`);

  if (!card || !valueNode || !barNode || !metaNode) {
    return;
  }

  const normalizedPercent = clampPercent(percent);
  const hasValue = isDataValuePresent(valueText);

  valueNode.textContent = hasValue ? valueText : "-";
  metaNode.textContent = metaText || "No live data yet";
  barNode.style.width = `${normalizedPercent ?? 0}%`;
  barNode.textContent = normalizedPercent === null || normalizedPercent < 14 ? "" : `${Math.round(normalizedPercent)}%`;
  card.dataset.state = hasValue || normalizedPercent !== null ? "ready" : "empty";
}

function renderMeters(data) {
  if (!hasAny(["meterBatteryCard", "meterLoadCard", "meterSolarCard", "meterChargeCard"])) {
    return;
  }

  const batteryPercent = pickDataNumber(data, ["Battery_Percent"], ["LiveData"]);
  const batteryVoltage = pickDataValue(data, ["Battery_Voltage", "Positive_Battery_Voltage"], ["LiveData"]);
  const batteryLoad =
    pickDataNumber(data, ["Battery_Load"], ["LiveData"]) ??
    (() => {
      const charge = pickDataNumber(data, ["Battery_Charge_Current"], ["LiveData"]);
      const discharge = pickDataNumber(data, ["Battery_Discharge_Current"], ["LiveData"]);
      if (charge === null && discharge === null) {
        return null;
      }
      return (charge ?? 0) - (discharge ?? 0);
    })();
  const chargeCurrent = pickDataNumber(data, ["Battery_Charge_Current"], ["LiveData"]);
  const loadPercent =
    pickDataNumber(data, ["AC_Out_Percent", "Output_Load_Percent"], ["LiveData"]) ??
    ratioToPercent(
      pickDataNumber(data, ["AC_Out_Watt", "AC_Output_Power", "Output_Power"], ["LiveData"]),
      pickDataNumber(data, ["AC_Out_Rating_Active_Power"], ["DeviceData"])
    );
  const loadPower = pickDataValue(data, ["AC_Out_Watt", "AC_Output_Power", "Output_Power"], ["LiveData"]);
  const loadVoltage = pickDataValue(data, ["AC_Out_Voltage", "AC_Output_Voltage"], ["LiveData"]);
  const solar1 = getSolarChannelInfo(data, 1);
  const solar2 = getSolarChannelInfo(data, 2);
  const solarPower = totalSolarPower(data);
  const solarPercent = ratioToPercent(
    solarPower,
    pickDataNumber(data, ["AC_Out_Rating_Active_Power"], ["DeviceData"])
  );
  const solarMeta = solarMetaText(data);
  const chargePower = pickDataValue(data, ["SCC_Charge_Power", "PV_Charging_Power"], ["LiveData"]);
  const maxChargeCurrent = pickDataNumber(data, ["Current_Max_Charging_Current"], ["DeviceData"]);
  const maxAcChargeCurrent = pickDataNumber(data, ["Current_Max_AC_Charging_Current"], ["DeviceData"]);
  const chargeLimitCurrent =
    maxChargeCurrent !== null || maxAcChargeCurrent !== null
      ? Math.max(maxChargeCurrent ?? 0, maxAcChargeCurrent ?? 0)
      : null;
  const dischargeLimitCurrent =
    (() => {
      const ratedPower = pickDataNumber(data, ["AC_Out_Rating_Active_Power"], ["DeviceData"]);
      const currentBatteryVoltage = pickDataNumber(data, ["Battery_Voltage", "Positive_Battery_Voltage"], ["LiveData"]);
      if (ratedPower === null || currentBatteryVoltage === null || currentBatteryVoltage <= 0) {
        return null;
      }
      return ratedPower / (currentBatteryVoltage * 0.9);
    })();
  const effectiveChargeCurrent = batteryLoad ?? chargeCurrent;
  const isDischarging = effectiveChargeCurrent !== null && effectiveChargeCurrent < 0;
  const activeCurrentLimit = isDischarging ? dischargeLimitCurrent : chargeLimitCurrent;
  const chargePercent =
    effectiveChargeCurrent !== null && activeCurrentLimit !== null && activeCurrentLimit > 0
      ? clampPercent((Math.abs(effectiveChargeCurrent) / activeCurrentLimit) * 100)
      : ratioToPercent(chargeCurrent, activeCurrentLimit);

  setMeter(
    "Battery",
    batteryPercent !== null ? `${Math.round(batteryPercent)} %` : formatReading(batteryVoltage, "V", 1),
    batteryPercent,
    joinMeta([
      formatReading(batteryVoltage, "V", 1),
      formatSignedReading(batteryLoad, "A", 1),
    ]) || "Battery data unavailable"
  );

  setMeter(
    "Load",
    loadPercent !== null ? `${Math.round(loadPercent)} %` : formatReading(loadPower, "W", 0),
    loadPercent,
    joinMeta([
      formatReading(loadPower, "W", 0),
      formatReading(loadVoltage, "V", 1),
    ]) || "Load data unavailable"
  );

  setMeter(
    "Solar",
    solarPower !== null
      ? `${Math.round(solarPower)} W`
      : formatReading(solar1.voltage ?? solar2.voltage, "V", 1),
    solarPercent,
    solarMeta || "Solar data unavailable"
  );

  setMeter(
    "Charge",
    effectiveChargeCurrent !== null
      ? formatSignedReading(effectiveChargeCurrent, "A", 1)
      : formatReading(chargePower, "W", 0),
    chargePercent,
    joinMeta([
      activeCurrentLimit !== null ? `Max ${formatCompactReading(activeCurrentLimit, "A", 0)}` : null,
      effectiveChargeCurrent !== null ? `Now ${formatSignedReading(effectiveChargeCurrent, "A", 1, true)}` : null,
    ]) || "Charge data unavailable"
  );
  setMeterLabel("Charge", isDischarging ? "Discharge" : "Charge");
}

function createOverviewRow(title, entries) {
  const row = document.createElement("div");
  row.className = "overview-row";

  const label = document.createElement("div");
  label.className = "overview-label";
  label.textContent = title;
  row.appendChild(label);

  const values = document.createElement("div");
  values.className = "overview-values";

  entries.forEach((entry) => {
    const chip = document.createElement("div");
    chip.className = "value-chip";

    const value = document.createElement("strong");
    value.textContent = entry.value;

    if (entry.label) {
      const key = document.createElement("small");
      key.textContent = entry.label;
      chip.appendChild(key);
    }

    chip.appendChild(value);
    values.appendChild(chip);
  });

  row.appendChild(values);
  return row;
}

function syncMqttModeSelection(changedId = "") {
  const jsonMode = byId("mqttJsonMode");
  const homeAssistant = byId("mqttHA");
  if (!jsonMode || !homeAssistant) {
    return;
  }

  if (changedId === "mqttJsonMode" && jsonMode.checked) {
    homeAssistant.checked = false;
    return;
  }

  if (changedId === "mqttHA" && homeAssistant.checked) {
    jsonMode.checked = false;
    return;
  }

  if (jsonMode.checked && homeAssistant.checked) {
    jsonMode.checked = false;
  }
}

function collectDs18Entries(data) {
  const sensorData = data?.LiveData && typeof data.LiveData === "object"
    ? data.LiveData
    : data?.EspData;
  if (!sensorData || typeof sensorData !== "object") {
    return [];
  }

  return Object.entries(sensorData)
    .map(([key, value]) => {
      const match = /^DS18B20_(\d+)$/.exec(key);
      if (!match || !isDataValuePresent(value)) {
        return null;
      }

      const display = formatReading(value, "C", 1);
      if (!display) {
        return null;
      }

      return {
        index: Number(match[1]),
        label: `S${match[1]}`,
        value: display,
      };
    })
    .filter(Boolean)
    .sort((left, right) => left.index - right.index)
    .map(({ label, value }) => ({ label, value }));
}

function renderOverview(data) {
  renderMeters(data);

  const container = byId("overviewRows");
  if (!container) {
    return;
  }

  const fragment = document.createDocumentFragment();
  let visibleGroups = 0;

  OVERVIEW_GROUPS.forEach((group) => {
    const entries = group.fields
      .map((field) => {
        let value = null;
        if (field.solarChannel) {
          value = getSolarChannelInfo(data, field.solarChannel).power;
        } else {
          value = pickDataValue(data, field.keys, field.sections);
        }
        if (!isDataValuePresent(value)) {
          return null;
        }

        const display =
          field.numeric === false
            ? String(value).trim()
            : formatReading(value, field.unit || "", field.decimals ?? 0);

        return display ? { label: normalizeOverviewLabel(field), value: display } : null;
      })
      .filter(Boolean);

    if (!entries.length) {
      return;
    }

    fragment.appendChild(createOverviewRow(group.title, entries));
    visibleGroups += 1;
  });

  const ds18Entries = collectDs18Entries(data);
  if (ds18Entries.length) {
    fragment.appendChild(createOverviewRow("DS18B20", ds18Entries));
    visibleGroups += 1;
  }

  if (!visibleGroups) {
    const empty = document.createElement("div");
    empty.className = "overview-empty";
    empty.textContent = "Waiting for inverter data.";
    container.replaceChildren(empty);
    return;
  }

  container.replaceChildren(fragment);
}

function renderStatus(data) {
  data = data || {};

  if (window.StatusBar && typeof window.StatusBar.applyStatus === "function") {
    window.StatusBar.applyStatus(data);
  }

  const protocolLabel = data.protocol || "-";
  setText("deviceProtocol", data.protocol === "MODBUS_POWMR" && data.powMrPiBus === "supported"
    ? protocolLabel + " · PI bus values detected"
    : protocolLabel);
  setText("deviceDetectedModel", getDeviceDetectedModel(data) || "-");
  setText("deviceFirmwareVersion", getDeviceFirmwareVersion(data) || "-");
  setText("deviceBuildVariant", data.buildVariant || data.build || "-");
  setText("devicename", data.deviceName || data.EspData?.Device_name || "Solar2MQTT");
  setText("pageTitleDevice", data.EspData?.Device_name || "Solar2MQTT");
  setText("loopbackInfo", data.loopback?.message || "-");

  const activeProtocol =
    data.Status?.protocol ||
    data.EspData?.detect_protocol_name ||
    data.protocol ||
    "";
  setText("metricPvPower", formatValue(totalSolarPower(data), " W"));
  setText("metricBatteryPercent", formatValue(data.LiveData?.Battery_Percent, " %"));
  setText("metricBatteryVoltage", formatValue(data.LiveData?.Battery_Voltage ?? data.LiveData?.Positive_Battery_Voltage, " V"));
  if (data.RawData && Object.prototype.hasOwnProperty.call(data.RawData, "CommandAnswer")) {
    setText("commandAnswer", data.RawData.CommandAnswer || "-");
  }

  renderOverview(data);
}

async function request(url, options = {}) {
  const response = await fetch(url, options);
  if (!response.ok) {
    throw new Error(`${response.status} ${response.statusText}`);
  }
  return response;
}

async function fetchJson(url, options = {}) {
  const response = await request(url, options);
  return response.json();
}

async function fetchText(url, options = {}) {
  const response = await request(url, options);
  return response.text();
}

async function postForm(url, form) {
  const body = new URLSearchParams();

  Array.from(form.elements).forEach((field) => {
    if (!field.name || field.disabled) {
      return;
    }

    const type = (field.type || "").toLowerCase();

    if (type === "submit" || type === "button" || type === "reset" || type === "file") {
      return;
    }

    if (type === "checkbox") {
      body.set(field.name, field.checked ? (field.value || "1") : "0");
      return;
    }

    if (type === "radio") {
      if (field.checked) {
        body.set(field.name, field.value);
      }
      return;
    }

    body.set(field.name, field.value ?? "");
  });

  return fetchJson(url, { method: "POST", body });
}

async function download(url, filename, type) {
  const response = await request(url);
  const payload = await response.arrayBuffer();
  const contentType = type || response.headers.get("content-type") || "application/octet-stream";
  const blob = new Blob([payload], { type: contentType });
  const anchor = document.createElement("a");
  const objectUrl = URL.createObjectURL(blob);

  anchor.href = objectUrl;
  anchor.download = filename;
  anchor.style.display = "none";
  document.body.appendChild(anchor);
  anchor.click();

  window.setTimeout(() => {
    URL.revokeObjectURL(objectUrl);
    anchor.remove();
  }, 1000);
}

async function loadSettings() {
  if (!hasAny(["networkForm", "mqttForm", "deviceForm"])) {
    return;
  }

  const data = await fetchJson("/api/settings");
  fillForm("networkForm", data.network);
  fillForm("mqttForm", data.mqtt);
  const mqttPassword = byId("mqttPassword");
  if (mqttPassword) {
    mqttPassword.value = "";
    mqttPassword.placeholder = data.mqtt?.passwordSet ? "Saved - leave blank to keep" : "Not set";
    byId("mqttForm").elements.namedItem("passwordClear").checked = false;
  }
  fillForm("deviceForm", data.device);
  syncMqttModeSelection();
  syncRangeValue("statusLedBrightness", "statusLedBrightnessValue");
}

async function loadStatus() {
  const statusData = await fetchJson("/api/status");
  renderStatus(statusData);

  if (!hasAny(["deviceDetectedModel", "deviceFirmwareVersion", "reportDeviceBtn"])) {
    return;
  }

  try {
    state.reportContext = await fetchJson("/api/data");
    renderStatus(statusData);
  } catch (error) {
  }
}

async function openReportDeviceForm() {
  const popup = window.open("", "_blank");
  if (popup) {
    popup.opener = null;
    try {
      popup.document.title = "Opening report form";
      popup.document.body.textContent = "Opening report form...";
    } catch (error) {
      // Ignore interim document access issues and continue with navigation.
    }
  }

  const [statusData, fullData] = await Promise.all([
    fetchJson("/api/status"),
    fetchJson("/api/data"),
  ]);
  state.reportContext = fullData;

  const params = new URLSearchParams();
  appendQueryValue(
    params,
    "protocol_detected",
    firstPresentValue([
      statusData?.protocol,
      fullData?.Status?.protocol,
      fullData?.EspData?.detect_protocol_name,
    ])
  );
  appendQueryValue(
    params,
    "protocol_id",
    firstPresentValue([
      fullData?.DeviceData?.Protocol_ID,
      statusData?.protocol,
    ])
  );
  appendQueryValue(
    params,
    "device_model_detected",
    getDeviceDetectedModel(fullData)
  );
  appendQueryValue(
    params,
    "firmware_version",
    getDeviceFirmwareVersion(fullData)
  );
  appendQueryValue(
    params,
    "build_variant",
    firstPresentValue([
      statusData?.buildVariant,
      statusData?.build,
    ])
  );

  const reportUrl = params.toString()
    ? `${REPORT_DEVICE_FORM_URL}?${params.toString()}`
    : REPORT_DEVICE_FORM_URL;
  if (popup) {
    popup.location.replace(reportUrl);
  } else {
    window.location.href = reportUrl;
  }
}

async function loadDataPreview() {
  if (!hasAny(["dataPreview", "commandAnswer"])) {
    return;
  }

  const data = (await fetchJson("/api/data")) || {};
  setText("commandAnswer", data.RawData?.CommandAnswer || "-");

  const preview = byId("dataPreview");
  if (preview) {
    preview.textContent = JSON.stringify(data, null, 2);
  }

  setText("dataPreviewMeta", `Last updated: ${new Date().toLocaleTimeString("en-GB")}`);
}

function getCommandAnswerValue(data) {
  const answer = data?.RawData?.CommandAnswer;
  return typeof answer === "string" ? answer.trim() : "";
}

async function waitForCommandAnswer(intervalMs = 500) {
  state.commandWaiting = true;
  showNotice("Command sent. Waiting for answer...");
  try {
    while (true) {
      try {
        const data = (await fetchJson("/api/data", { cache: "no-store" })) || {};
        if (getCommandAnswerValue(data)) return data;
      } catch (error) {
        // A temporary polling failure must not resend the command or end the wait.
      }
      await new Promise((resolve) => window.setTimeout(resolve, intervalMs));
    }
  } finally {
    state.commandWaiting = false;
  }
}

// Poll status only. Never repeat a baseline/compare when an answer is delayed.
async function waitForPowmrHunt(data) {
  if (!getCommandAnswerValue(data).startsWith("POWMR_HUNT RUNNING")) return data;
  let cancelRequested = false;
  const cancel = document.createElement("button");
  cancel.type = "button";
  cancel.textContent = "Stop search";
  cancel.addEventListener("click", () => { cancelRequested = true; cancel.disabled = true; });
  byId("commandForm")?.appendChild(cancel);
  try {
    while (getCommandAnswerValue(data).startsWith("POWMR_HUNT RUNNING")) {
      setText("commandAnswer", getCommandAnswerValue(data));
      showNotice("Register search is running. Waiting for completion...");
      await new Promise((resolve) => window.setTimeout(resolve, 3000));
      const body = new URLSearchParams();
      body.set("command", cancelRequested ? "powmr hunt cancel" : "powmr hunt status");
      // Status/cancel are idempotent, unlike start. A lost HTTP reply is safe to retry.
      try {
        await fetchJson("/api/command", { method: "POST", body });
        data = await waitForCommandAnswer();
      } catch (error) {
        showNotice("Connection interrupted. Still waiting for the result...");
      }
    }
    const resultBody = new URLSearchParams();
    resultBody.set("command", "powmr hunt result");
    await fetchJson("/api/command", { method: "POST", body: resultBody });
    return await waitForCommandAnswer();
  } finally {
    cancel.remove();
  }
}

const commandHistoryKey = "solar2mqtt.commandHistory";
let commandHistory = [];

function renderCommandHistory() {
  const list = byId("commandHistory");
  if (!list) return;
  list.replaceChildren();
  for (const command of commandHistory) {
    const option = document.createElement("option");
    option.value = command;
    list.appendChild(option);
  }
}

function loadCommandHistory() {
  try {
    const saved = JSON.parse(localStorage.getItem(commandHistoryKey) || "[]");
    commandHistory = Array.isArray(saved)
      ? [...new Set(saved.filter(value => typeof value === "string" && value.trim() && value.length <= 256))].slice(0, 50)
      : [];
  } catch (error) {
    commandHistory = [];
  }
  renderCommandHistory();
}

function rememberCommand(command) {
  command = command.trim();
  if (!command || command.length > 256) return;
  commandHistory = [command, ...commandHistory.filter(value => value !== command)].slice(0, 50);
  try { localStorage.setItem(commandHistoryKey, JSON.stringify(commandHistory)); } catch (error) {}
  renderCommandHistory();
}

async function runConsoleCommand(handler) {
  if (state.commandBusy) return;
  state.commandBusy = true;
  const controls = [...document.querySelectorAll(
    '#commandForm button, #commandForm input[type="submit"], #socDiagBtn, #bmsDiagBtn, #powmrWatchBtn'
  )];
  const disabled = controls.map((node) => node.disabled);
  controls.forEach((node) => { node.disabled = true; });
  try {
    return await handler();
  } finally {
    state.commandBusy = false;
    controls.forEach((node, index) => { node.disabled = disabled[index]; });
  }
}

function focusPreview(previewId) {
  const preview = byId(previewId);
  if (!preview) {
    return;
  }

  preview.classList.add("preview-focus");
  preview.scrollIntoView({ behavior: "smooth", block: "center" });

  if (state.previewFocusTimers[previewId]) {
    window.clearTimeout(state.previewFocusTimers[previewId]);
  }

  state.previewFocusTimers[previewId] = window.setTimeout(() => {
    preview.classList.remove("preview-focus");
    delete state.previewFocusTimers[previewId];
  }, 1400);
}

function connectStatusSocket() {
  const protocol = window.location.protocol === "https:" ? "wss" : "ws";
  state.statusSocket = new WebSocket(`${protocol}://${window.location.host}/ws-status`);
  state.statusSocket.onmessage = (event) => {
    renderStatus(JSON.parse(event.data));
  };
  state.statusSocket.onerror = () => {
    try {
      state.statusSocket.close();
    } catch (error) {
    }
  };
  state.statusSocket.onclose = () => {
    window.setTimeout(connectStatusSocket, 2000);
  };
}

function bindSubmit(formId, handler) {
  const form = byId(formId);
  if (!form) {
    return;
  }

  form.addEventListener("submit", async (event) => {
    event.preventDefault();
    clearNotice();

    try {
      const form = event.currentTarget;
      if (formId === "commandForm") {
        if (!byId("commandInput")?.value.trim()) return;
        await runConsoleCommand(() => handler(form));
      } else {
        await handler(form);
      }
    } catch (error) {
      showNotice(error.message, true);
    }
  });
}

function bindClick(id, handler) {
  const button = byId(id);
  if (!button) {
    return;
  }

  button.addEventListener("click", async () => {
    clearNotice();

    try {
      if (["socDiagBtn", "bmsDiagBtn", "powmrWatchBtn"].includes(id)) {
        await runConsoleCommand(handler);
      } else {
        await handler();
      }
    } catch (error) {
      showNotice(error.message, true);
    }
  });
}

window.addEventListener("DOMContentLoaded", async () => {
  loadCommandHistory();
  connectStatusSocket();
  await Promise.allSettled([loadStatus(), loadSettings()]);

  bindSubmit("networkForm", async (form) => {
    const result = await postForm("/api/settings/network", form);
    showNotice(result?.message || "Network settings saved.");
  });

  bindSubmit("mqttForm", async (form) => {
    const result = await postForm("/api/settings/mqtt", form);
    await loadSettings();
    showNotice(result?.message || "MQTT settings applied.");
  });

  bindSubmit("deviceForm", async (form) => {
    const result = await postForm("/api/settings/device", form);
    showNotice(result?.message || "Device settings applied.");
  });






  bindSubmit("commandForm", async (form) => {
    const submittedCommand = byId("commandInput")?.value || "";
    await postForm("/api/command", form);
    rememberCommand(submittedCommand);
    const commandInput = byId("commandInput");
    if (commandInput) {
      commandInput.value = "";
    }
    let data = await waitForCommandAnswer();
    data = await waitForPowmrHunt(data);
    setText("commandAnswer", data.RawData?.CommandAnswer || "-");

    const preview = byId("dataPreview");
    if (preview) {
      preview.textContent = JSON.stringify(data || {}, null, 2);
    }
    setText("dataPreviewMeta", `Last updated: ${new Date().toLocaleTimeString("en-GB")}`);

    if (getCommandAnswerValue(data)) {
      showNotice("Command answer received.");
    } else {
      showNotice("Command sent. No answer received yet.", true);
    }
  });

  bindSubmit("otaForm", async () => {
    const fileInput = byId("firmwareFile");
    if (!fileInput || !fileInput.files.length) {
      throw new Error("Please select a firmware file first.");
    }

    const formData = new FormData();
    formData.append("update", fileInput.files[0]);
    await fetchJson("/update", { method: "POST", body: formData });
    showNotice("Firmware uploaded. Restart is being prepared.");
  });

  bindSubmit("restoreForm", async () => {
    const fileInput = byId("settingsRestoreFile");
    if (!fileInput || !fileInput.files.length) {
      throw new Error("Please select a settings file first.");
    }

    const content = await fileInput.files[0].text();
    await fetchJson("/api/settings/restore", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: content,
    });

    showNotice("Settings imported. Restart is being prepared.");
  });

  bindClick("loopbackBtn", async () => {
    await fetchJson("/api/loopback/start", { method: "POST" });
    showNotice("Loopback test started.");
  });

  bindClick("haBtn", async () => {
    await fetchJson("/api/mqtt/discovery", { method: "POST" });
    showNotice("HA discovery triggered.");
  });

  bindClick("backupBtn", async () => {
    await download("/api/settings/backup", "solar2mqtt-settings.json", "application/json");
  });

  bindClick("reportBtn", async () => {
    await download("/api/debug/report", "solar2mqtt-debug.txt", "text/plain");
  });

  bindClick("reportDeviceBtn", async () => {
    await openReportDeviceForm();
    showNotice("Report form opened.");
  });

  bindClick("previewDataBtn", async () => {
    await loadDataPreview();
    focusPreview("dataPreview");
    showNotice("JSON data loaded.");
  });

  bindClick("socDiagBtn", async () => {
    const body = new URLSearchParams();
    body.set("command", "powmr socdiag");
    await fetchJson("/api/command", { method: "POST", body });
    const data = await waitForCommandAnswer();
    const answer = data.RawData?.CommandAnswer || "-";
    setText("commandAnswer", answer);
    const preview = byId("dataPreview");
    if (preview) {
      preview.textContent = JSON.stringify(data || {}, null, 2);
    }
    setText("dataPreviewMeta", `Last updated: ${new Date().toLocaleTimeString("en-GB")}`);
    if (answer && answer !== "-") {
      showNotice("SOC history loaded.");
    } else {
      showNotice("SOC history command sent. No answer received yet.", true);
    }
  });

  bindClick("bmsDiagBtn", async () => {
    const body = new URLSearchParams();
    body.set("command", "powmr bmsdiag");
    await fetchJson("/api/command", { method: "POST", body });
    const data = await waitForCommandAnswer();
    const answer = data.RawData?.CommandAnswer || "-";
    setText("commandAnswer", answer);
    const preview = byId("dataPreview");
    if (preview) {
      preview.textContent = JSON.stringify(data || {}, null, 2);
    }
    setText("dataPreviewMeta", `Last updated: ${new Date().toLocaleTimeString("en-GB")}`);
    if (answer.startsWith("POWMR_BMS_DIAG")) {
      showNotice("BMS / SOC snapshot loaded.");
    } else if (answer && answer !== "-") {
      showNotice(answer, true);
    } else {
      showNotice("BMS / SOC snapshot command sent. No answer received yet.", true);
    }
  });

  bindClick("powmrWatchBtn", async () => {
    const body = new URLSearchParams();
    body.set("command", "powmr watch");
    await fetchJson("/api/command", { method: "POST", body });
    const data = await waitForCommandAnswer();
    const answer = data.RawData?.CommandAnswer || "-";
    setText("commandAnswer", answer);
    const preview = byId("dataPreview");
    if (preview) {
      preview.textContent = JSON.stringify(data || {}, null, 2);
    }
    setText("dataPreviewMeta", `Last updated: ${new Date().toLocaleTimeString("en-GB")}`);
    if (answer.startsWith("POWMR_WATCH")) {
      showNotice("Register watch snapshot loaded.");
    } else if (answer && answer !== "-") {
      showNotice(answer, true);
    } else {
      showNotice("Register watch command sent. No answer received yet.", true);
    }
  });


  bindClick("rebootBtn", async () => {
    await fetchJson("/api/reboot", { method: "POST" });
    showNotice("Reboot triggered.");
  });

  const mqttJsonMode = byId("mqttJsonMode");
  const mqttHA = byId("mqttHA");
  if (mqttJsonMode && mqttHA) {
    mqttJsonMode.addEventListener("change", () => {
      syncMqttModeSelection("mqttJsonMode");
    });
    mqttHA.addEventListener("change", () => {
      syncMqttModeSelection("mqttHA");
    });
    syncMqttModeSelection();
  }

  const ledBrightness = byId("statusLedBrightness");
  if (ledBrightness) {
    ledBrightness.addEventListener("input", () => {
      syncRangeValue("statusLedBrightness", "statusLedBrightnessValue");
    });
    syncRangeValue("statusLedBrightness", "statusLedBrightnessValue");
  }

  await loadDataPreview();
});
