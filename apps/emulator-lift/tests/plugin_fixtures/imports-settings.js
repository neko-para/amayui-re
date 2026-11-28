// v2 夹具 · 依赖 import：插件 import 内置 `settings` module（宿主已预加载一次）⇒ JS 去重，
// 不得出现第二个 settings 注册项。
import { SETTINGS_SCHEMA_DOMAIN } from "../../scripts/plugins/settings.ts";

const plugin = {
    name: "imports-settings",
    start() {
        log.info(`imports-settings: schema=${SETTINGS_SCHEMA_DOMAIN}`);
    },
};

registerPlugin(plugin);
