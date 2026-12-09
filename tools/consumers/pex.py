from pathlib import Path
import sys,json,struct
_tools=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(_tools))
import importlib.util
spec=importlib.util.spec_from_file_location("verify",_tools/"verify-papyrus.py");mod=importlib.util.module_from_spec(spec);spec.loader.exec_module(mod)
NativePex,require=mod.NativePex,mod.require
class Pex(NativePex):
 def function(self,name):
  result=self.name();doc=self.name();flags4=self.number('I');flags=self.number('B')
  params=[(self.name(),self.name()) for _ in range(self.number('H'))]
  locals_=[(self.name(),self.name()) for _ in range(self.number('H'))]
  instructions=[]
  arity=[0]+[3]*9+[2]*5+[3]*5+[1,2,2,3,2,3,1,3,3,3,2,2,3,3,4,4,3,1,3,3,5,5,3,3,1,3,1,6,0,0,1]
  for idx in range(self.number('H')):
   offset=self.pos;op=self.number('B');assert op<len(arity),(name,op,offset)
   args=[self.value() for _ in range(arity[op])]
   if op in (23,24,25,48,49,50):
    n=self.value();assert isinstance(n,int) and 0<=n<1024
    args += [[self.value() for _ in range(n)]]
   instructions.append({'index':idx,'offset':offset,'opcode':op,'args':args})
  f={'name':name,'result':result,'parameters':params,'locals':locals_,'flags':flags,'instructions':instructions}
  self.functions.append(f);return f
 def read(self):
  self.functions=[];self.members=[];self.variables=[];self.objects=[];self.parents=[]
  assert self.number('I')==0xFA57C0DE
  assert self.number('B')==3
  self.number('B');assert self.number('H')==4
  self.skip(8);self.text();self.text();self.text()
  self.strings=[self.text() for _ in range(self.number('H'))]
  if self.number('B'):
   self.skip(8)
   for _ in range(self.number('H')):self.skip(7);self.skip(2*self.number('H'))
   for _ in range(self.number('H')):self.skip(10);self.skip(2*self.number('H'))
   for _ in range(self.number('H')):self.skip(4);self.skip(2*self.number('H'))
  self.skip(3*self.number('H'))
  for _ in range(self.number('H')):
   obj=self.name();size=self.number('I');parent=self.name();self.name();self.skip(5);self.name();self.objects.append(obj);self.parents.append(parent)
   for _ in range(self.number('H')):
    st=self.name()
    for _ in range(self.number('H')):
     member,typ=self.name(),self.name();self.skip(4);v=self.value();self.skip(1);self.name()
     self.members.append({'struct':st,'name':member,'type':typ,'default':v})
   for _ in range(self.number('H')):
    name,typ=self.name(),self.name();self.skip(4);v=self.value();self.skip(1);self.variables.append((name,typ,v))
   for _ in range(self.number('H')):self.name()
   for _ in range(self.number('H')):
    prop=self.name();self.name();self.name();self.skip(4);flags=self.number('B')
    if flags&4:self.name()
    else:
     if flags&1:self.function(prop+'.get')
     if flags&2:self.function(prop+'.set')
   for _ in range(self.number('H')):
    state=self.name()
    for _ in range(self.number('H')):self.function(self.name())
  assert self.pos==len(self.data),(self.pos,len(self.data))
  return {'objects':self.objects,'parents':self.parents,'functions':self.functions,'members':self.members,'variables':self.variables}
