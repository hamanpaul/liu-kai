#include "../wix/legacy-recovery-runner.hpp"
#include "../wix/registration-error.hpp"
#include <iostream>

// The PowerShell runner owns this temporary HKCU subtree. Never touch real COM keys.
static bool check_conflict_messages(HKEY sandbox) {
 using liukai::wix_registration::failure_message;
 const auto conflict=HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
 const auto profile=[&](bool machine){return failure_message(L"legacy-profile",conflict,machine,sandbox);};
 const auto contains=[](const std::wstring& text,const wchar_t* part){return text.find(part)!=std::wstring::npos;};
 #define CHECK(v) do { if(!(v)){std::cerr<<#v<<" at "<<__LINE__<<'\n';return false;} } while(0)
 CHECK(contains(profile(true),L"HKLM")&&!contains(profile(true),L"R60"));
 HKEY server=nullptr;
 const auto key=L"Software\\Classes\\CLSID\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\InprocServer32";
 CHECK(RegCreateKeyExW(sandbox,key,0,nullptr,0,KEY_ALL_ACCESS|KEY_WOW64_64KEY,nullptr,&server,nullptr)==ERROR_SUCCESS);
 struct Close {HKEY h;~Close(){RegCloseKey(h);}} close{server};
 const auto write=[&](const std::wstring& path,DWORD type=REG_SZ){
     return RegSetValueExW(server,nullptr,0,type,reinterpret_cast<const BYTE*>(path.c_str()),
         static_cast<DWORD>((path.size()+1)*sizeof(wchar_t)))==ERROR_SUCCESS;
 };
 const std::wstring version=L"0.0.0-dev.20261026.r60.machine-com-x64";
 const std::wstring prefix=L"D:\\PrivateRoot\\versions\\",tail=L"\\x64\\BoshiamyTsf.dll";
 const auto path=prefix+version+tail;
 CHECK(write(path));
 const auto message=profile(true);
 CHECK(contains(message,L"HKLM")&&contains(message,L"R60")&&contains(message,L"#35"));
 CHECK(contains(message,L"LiuKai registration: legacy-profile HRESULT=2147942583"));
 CHECK(!contains(message,L"PrivateRoot"));
 CHECK(contains(profile(false),L"HKCU")&&!contains(profile(false),L"R60"));
 CHECK(failure_message(L"legacy-profile",E_ACCESSDENIED,true,sandbox)==L"LiuKai registration: legacy-profile HRESULT=2147942405");
 const auto categories=failure_message(L"modern-categories",conflict,false,sandbox);
 CHECK(contains(categories,L"TSF")&&contains(categories,L"#35")&&!contains(categories,L"R60"));
 CHECK(contains(categories,L"modern-categories HRESULT=2147942583"));
 CHECK(contains(profile(true),L"R60")); // The previous reads must leave the registration intact.
 CHECK(write(prefix+version+L".1"+tail)&&!contains(profile(true),L"R60"));
 CHECK(write(prefix+version+L"\\x86\\BoshiamyTsf.dll")&&!contains(profile(true),L"R60"));
 CHECK(write(path+L".bak")&&!contains(profile(true),L"R60"));
 CHECK(write(path,REG_EXPAND_SZ)&&!contains(profile(true),L"R60"));
 CHECK(write(path+L'\0'+L"hidden")&&!contains(profile(true),L"R60"));
 #undef CHECK
 return true;
}
int wmain(int argc,wchar_t** argv){
 if(argc!=7)return 1;auto narrow=[](const wchar_t* p){std::wstring w(p);return std::string(w.begin(),w.end());};
 const std::string proof=narrow(argv[2]),version=narrow(argv[3]),manifest=narrow(argv[4]),helper=narrow(argv[5]);
 std::map<std::string,std::string> parsed;if(!liukai::wix_legacy_recovery::decode_proof(proof,parsed))return 2;
 if(liukai::wix_legacy_recovery::decode_proof(proof+";support/foreign="+std::string(64,'a'),parsed))return 3;
 {liukai::wix_legacy_recovery::LockedFiles locks;if(!liukai::wix_legacy_recovery::verify_helpers(argv[1],version,manifest,helper,proof,locks))return 4;}
 {liukai::wix_legacy_recovery::LockedFiles locks;if(liukai::wix_legacy_recovery::verify_helpers(argv[1],version,manifest,std::string(64,'0'),proof,locks))return 5;}
 const auto logDir=std::filesystem::path(argv[1])/L"test-logs";std::wstring report;
 DWORD code=liukai::wix_legacy_recovery::run_script(argv[1],L"test-sid",L"test-v1",manifest,helper,std::string(64,'a'),proof,logDir,&report);
 if(code!=0||report.empty())return 6;
 std::ifstream log(std::filesystem::path(report),std::ios::binary);std::string text((std::istreambuf_iterator<char>(log)),std::istreambuf_iterator<char>());
 if(text.find("recovery-fixture-ok")==std::string::npos)return 7;
 HKEY sandbox=nullptr;if(RegOpenKeyExW(HKEY_CURRENT_USER,argv[6],0,KEY_ALL_ACCESS|KEY_WOW64_64KEY,&sandbox)!=ERROR_SUCCESS)return 8;
 if(!check_conflict_messages(sandbox)){RegCloseKey(sandbox);return 14;}
 bool found=true;if(liukai::wix_legacy_recovery::orphan_present(sandbox,found)!=S_OK||found){RegCloseKey(sandbox);return 9;}
 HKEY key=nullptr;const wchar_t* profile=L"Software\\Microsoft\\CTF\\TIP\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\LanguageProfile\\0x00000404\\{7254A21F-6EB1-4217-A42C-C27301175D90}";
 const wchar_t* marker=L"Software\\LiuKai\\Installer\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\Profile";
 if(RegCreateKeyExW(sandbox,profile,0,nullptr,0,KEY_ALL_ACCESS|KEY_WOW64_64KEY,nullptr,&key,nullptr)!=ERROR_SUCCESS){RegCloseKey(sandbox);return 10;}RegCloseKey(key);
 if(liukai::wix_legacy_recovery::orphan_present(sandbox,found)!=HRESULT_FROM_WIN32(ERROR_INVALID_STATE)){RegCloseKey(sandbox);return 11;}
 if(RegCreateKeyExW(sandbox,marker,0,nullptr,0,KEY_ALL_ACCESS|KEY_WOW64_64KEY,nullptr,&key,nullptr)!=ERROR_SUCCESS){RegCloseKey(sandbox);return 12;}RegCloseKey(key);
 if(liukai::wix_legacy_recovery::orphan_present(sandbox,found)!=S_OK||!found){RegCloseKey(sandbox);return 13;}RegCloseKey(sandbox);
 std::cout<<"legacy_recovery_runner_tests_passed\n";return 0;
}
