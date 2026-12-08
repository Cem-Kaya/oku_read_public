import json, re
from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).parent
xml=ET.parse(root/'Package.wxs');ns={'w':'http://wixtoolset.org/schemas/v4/wxs'}
rows={r.attrib['Action']:r.attrib for r in xml.findall('.//w:ProgressText',ns)}
expected=json.loads((root/'progress_text.json').read_text())
for action,message in expected.items():
 assert rows[action]['Message']==message and not rows[action].get('Template')
for action,row in rows.items():
 assert not re.search(r'\[\d+\]',row['Message'])
 assert not re.search(r'\[\d+\]',row.get('Template','')) or (action=='InstallModels' and row['Template']=='[1]')
print(f'progress contracts: {len(expected)+len(rows)*2} passed')

package=xml.getroot().find('w:Package',ns)
seq=package.find('w:InstallExecuteSequence',ns)
custom={r.attrib['Action']:r.attrib for r in seq.findall('w:Custom',ns)}
assert custom['CloseOkuRead']['Before']=='InstallValidate'
assert custom['CloseOkuRead']['Condition']=='NOT UPGRADINGPRODUCTCODE'
assert custom['LaunchOkuRead']['After']=='InstallFinalize'
assert 'REMOVE' in custom['LaunchOkuRead']['Condition'] and 'UILevel < 5' in custom['LaunchOkuRead']['Condition']
events=package.findall('w:UI/w:Publish',ns)
assert len(events)==1 and events[0].attrib['Dialog']=='ExitDialog' and events[0].attrib['Control']=='Finish'
assert 'REMOVE' in events[0].attrib['Condition'] and 'OKUREAD_LAUNCH' in events[0].attrib['Condition']
print('sequence and success-only launch source contracts: 6 passed')
