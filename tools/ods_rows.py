import sys, zipfile, xml.etree.ElementTree as ET
NS={'table':'urn:oasis:names:tc:opendocument:xmlns:table:1.0','text':'urn:oasis:names:tc:opendocument:xmlns:text:1.0'}
def rows(path):
    with zipfile.ZipFile(path) as z:
        root=ET.fromstring(z.read('content.xml'))
    for tr in root.iter('{%s}table-row'%NS['table']):
        out=[]
        for tc in tr.findall('table:table-cell',NS):
            rep=int(tc.get('{%s}number-columns-repeated'%NS['table'],'1'))
            txt='\n'.join(''.join(p.itertext()) for p in tc.findall('text:p',NS))
            out.extend([txt]*min(rep,20))
        while out and not out[-1]: out.pop()
        if out: yield out
if __name__=='__main__':
    for p in sys.argv[1:]:
        print('==',p)
        for i,r in enumerate(rows(p)):
            if i>=4: break
            print(r)
