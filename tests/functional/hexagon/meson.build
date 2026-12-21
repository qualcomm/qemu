# SPDX-License-Identifier: GPL-2.0-or-later

tests_hexagon_system_thorough = [
  'arch_tests',
  'qcom_dsp_firmware',
  'qcs6490_cdsp',
  'systests',
  'hlx',
  'linux',
  'minivm',
  'minivm_linux',
]

test_hexagon_timeouts = {
  'arch_tests': 180,
  'qcom_dsp_firmware': 240,
  'qcs6490_cdsp': 480,
  'systests': 180,
  'hlx': 180,
  'linux': 240,
  'minivm_linux': 360,
}

if get_option('asan') or get_option('ubsan')
  test_hexagon_timeouts += { 'linux': 900, 'qcs6490_cdsp': 900 }
endif
