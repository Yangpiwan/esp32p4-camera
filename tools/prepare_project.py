"""配置前修正本地 UVC 和无线组件锁。只改路径，不改版本、hash 或硬件设置。"""
from pathlib import Path
import json
import os
import yaml


def prepare(project):
    project = Path(project).resolve()
    lock = project / 'dependencies.lock'
    component = project / 'components/espressif__usb_device_uvc'
    if not (component / 'CMakeLists.txt').is_file():
        raise RuntimeError('交接源码缺少本地 UVC 组件，停止配置')
    original = yaml.safe_load(lock.read_text(encoding='utf-8-sig'))
    expected = 'espressif/usb_device_uvc'
    local = {name for name, dependency in original['dependencies'].items()
             if dependency['source']['type'] == 'local'}
    allowed = {expected} | {'espressif/' + n for n in ('esp_hosted','esp_wifi_remote','eppp_link','wifi_remote_over_eppp','esp_serial_slave_link')}
    if local not in ({expected}, allowed):
        raise RuntimeError('本地依赖集合与本项目不符，拒绝保留外部组件路径：' + ','.join(sorted(local)))
    source = original['dependencies'][expected]['source']
    actual = str(component)
    changed = source.get('path') != actual
    for dep in local - {expected}:
        src = original['dependencies'][dep]['source']
        path = project / 'components' / dep.replace('/','__')
        if not (path / 'CMakeLists.txt').is_file():
            raise RuntimeError(dep)
        if src['path'] != str(path):
            changed = True
            src['path'] = str(path)
    if changed:
        # Component Manager 会再次写绝对路径；每次 CMake 配置先按当前项目修正。
        source['path'] = actual
        content = yaml.safe_dump(original, allow_unicode=True, sort_keys=False)
        if yaml.safe_load(content) != original:
            raise RuntimeError('组件锁序列化不一致，未写入')
        temporary = lock.with_name(lock.name + '.prepare-tmp')
        temporary.write_text(content, encoding='utf-8', newline='\n')
        os.replace(temporary, lock)
    return {'local_dependency':expected, 'path':actual, 'changed':changed}


if __name__ == '__main__':
    print(json.dumps(prepare(Path(__file__).resolve().parent.parent), ensure_ascii=False))
