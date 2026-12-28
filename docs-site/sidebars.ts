import type {SidebarsConfig} from '@docusaurus/plugin-content-docs';

const sidebars: SidebarsConfig = {
  docs: [
    'intro',
    'concepts',
    'architecture',
    {
      type: 'category',
      label: '教程',
      items: [
        'tutorials/quick-start',
        {
          type: 'category',
          label: '配网',
          items: [
            'tutorials/pair-overall',
            'tutorials/scan-by-device',
            'tutorials/scan-by-app',
            'tutorials/openapi-activate-new',
            'tutorials/pair-by-ble',
            'tutorials/ble-only-activate',
          ],
        },
        {
          type: 'category',
          label: '纯 BLE 产品',
          items: [
            'tutorials/ble-only/custom-product',
            'tutorials/ble-only/extract-schema',
            'tutorials/ble-only/ai-earphones',
            'tutorials/ble-only/curtain',
          ],
        },
        {
          type: 'category',
          label: 'AI功能',
          items: [
            'tutorials/chat',
            'tutorials/music-play',
            'tutorials/edu-camera',
            'tutorials/agent-trigger',
          ],
        },
      ],
    },
    {
      type: 'category',
      label: '用户指南',
      items: [
        {
          type: 'category',
          label: '云端配置',
          items: [
            'guides/create-cloud-project',
            'guides/dp-basics',
            'guides/create-agent',
            'guides/create-workflow',
          ],
        },
        {
          type: 'category',
          label: '端侧处理',
          items: [
            'guides/audio-format',
            'guides/vad-and-interrupt',
            'guides/dp-persistence',
            'guides/device-mcp',
            'guides/workflow-variables',
            'guides/ota-upgrade',
            'guides/atop-generic-call',
            'guides/ai-role-management',
            'guides/tls-cert-verification',
            'guides/compile-time-knobs',
            'guides/weather-service',
            'guides/time-service',
          ],
        },
        {
          type: 'category',
          label: '平台移植',
          items: [
            'guides/porting-to-new-platform',
            'guides/ble-porting',
          ],
        },
      ],
    },
    {
      type: 'category',
      label: 'SDK 参考',
      items: [
        'reference/rtc-tcp-client',
        'reference/rtc-client',
        'reference/iot-client',
        'reference/biz-client',
        'reference/tuya-ble',
      ],
    },
    'get-authkey',
    'faq',
  ],
};

export default sidebars;
