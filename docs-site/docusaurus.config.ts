import {dirname, resolve} from 'node:path';
import {themes as prismThemes} from 'prism-react-renderer';
import type {Config} from '@docusaurus/types';
import type * as Preset from '@docusaurus/preset-classic';

const developerUrl = process.env.DOCUSAURUS_CURRENT_LOCALE === 'en'
  ? 'https://developer.tuya.com/en/'
  : 'https://developer.tuya.com/cn/';

const config: Config = {
  title: 'Tuya Agentic-kit',
  tagline: 'Multimodal AI SDK for IoT Devices',
  favicon: 'img/agentic-kit-favicon.svg',

  future: {
    v4: true,
    experimental_vcs: 'git-ad-hoc',
  },

  url: 'https://agentic-kit.tuya.com',
  baseUrl: '/',

  organizationName: 'tuya',
  projectName: 'agentic-kit',

  onBrokenLinks: 'throw',

  i18n: {
    defaultLocale: 'zh-Hans',
    locales: ['zh-Hans', 'en'],
    localeConfigs: {
      'zh-Hans': {
        label: '简体中文',
        htmlLang: 'zh-Hans',
      },
      en: {
        label: 'English',
        htmlLang: 'en',
      },
    },
  },

  markdown: {
    mermaid: true,
    mdx1Compat: {
      headingIds: true,
      admonitions: true,
    },
  },
  themes: ['@docusaurus/theme-mermaid'],

  plugins: [
    function languageServerTypesEsm() {
      return {
        name: 'language-server-types-esm',
        configureWebpack() {
          return {
            resolve: {
              alias: {
                // Mermaid's UMD dependency passes require as a value, confusing the server bundler.
                'vscode-languageserver-types$': resolve(
                  dirname(require.resolve('vscode-languageserver-types')),
                  '../esm/main.js',
                ),
              },
            },
          };
        },
      };
    },
  ],

  presets: [
    [
      'classic',
      {
        docs: {
          sidebarPath: './sidebars.ts',
          routeBasePath: 'docs',
        },
        blog: false,
        sitemap: {lastmod: 'datetime'},
        theme: {
          customCss: './src/css/custom.css',
        },
      } satisfies Preset.Options,
    ],
  ],

  themeConfig: {
    colorMode: {
      defaultMode: 'light',
      disableSwitch: true,
      respectPrefersColorScheme: false,
    },
    navbar: {
      title: 'Tuya Agentic-kit',
      items: [
        {
          type: 'docSidebar',
          sidebarId: 'docs',
          position: 'left',
          label: '文档',
        },
        {
          type: 'localeDropdown',
          position: 'right',
        },
        {
          href: developerUrl,
          label: '涂鸦开发者',
          position: 'right',
        },
        {
          href: 'https://github.com/tuya/agentic-kit',
          label: 'GitHub',
          position: 'right',
        },
      ],
    },
    footer: {
      style: 'dark',
      links: [
        {
          title: '文档',
          items: [
            { label: '介绍', to: '/docs/intro' },
            { label: '快速开始', to: '/docs/tutorials/quick-start' },
            { label: 'FAQ', to: '/docs/faq' },
          ],
        },
        {
          title: 'SDK 参考',
          items: [
            { label: 'RTC TCP Client', to: '/docs/reference/rtc-tcp-client' },
            { label: 'RTC Client', to: '/docs/reference/rtc-client' },
            { label: 'IoT Client', to: '/docs/reference/iot-client' },
          ],
        },
        {
          title: '资源',
          items: [
            { label: '涂鸦 IoT 平台', href: 'https://iot.tuya.com' },
            { label: '涂鸦开发者文档', href: developerUrl },
          ],
        },
      ],
      copyright: `Copyright \u00a9 ${new Date().getFullYear()} Tuya Inc. Built with Docusaurus.`,
    },
    prism: {
      theme: prismThemes.github,
      darkTheme: prismThemes.dracula,
      additionalLanguages: ['c', 'json', 'bash', 'python'],
    },
  } satisfies Preset.ThemeConfig,
};

export default config;
