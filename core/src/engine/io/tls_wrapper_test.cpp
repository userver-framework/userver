#include <userver/utest/utest.hpp>

#include <openssl/opensslv.h>
#include <openssl/ssl.h>
#include <sys/socket.h>

#include <chrono>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <engine/io/tests/net_listener.hpp>
#include <userver/crypto/ssl_ctx.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/get_all.hpp>
#include <userver/engine/io/exception.hpp>
#include <userver/engine/io/socket.hpp>
#include <userver/engine/io/tls_wrapper.hpp>
#include <userver/engine/single_consumer_event.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/wait_any.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/async.hpp>

USERVER_NAMESPACE_BEGIN

namespace {

namespace io = engine::io;
using Deadline = engine::Deadline;
using TcpListener = engine::io::tests::TcpListener;

// Certificates for testing were generated via the following command:
// openssl req -x509 -sha256 -nodes -newkey rsa:2048
//    -days 3650 -subj '/CN=tlswrapper_test'
//    -keyout testing_priv.key -out testing_cert.crt
//
// NOTE: Ubuntu 20.04 requires RSA of at least 2048 length

constexpr auto key = R"(-----BEGIN PRIVATE KEY-----
MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQC/yvHZDWFPnDJQ
/1NCDvmj2n3osGSv9+Hl1Caguv5IHSwn8XihcGiPHmm6NFEMU1dZjgUVaZ39nIka
adUI+7dP6SKOYygjtJnJpCNDRKdvO3Axz31gO9DUnOdu7unn4q1ydIYM6To/cwWz
shYFxoGEGwJzIKp93aRX0qMbz3HlUMVlo9tgwflmU4Qm1nYktJVLbsGsUcVPMB3J
+HJq7ciGFs70JH2O6OAISPdSy0+kUhv2u8zN8fRMBMRxn56ZrW66Vyj1C57uJxoW
9U8oEx+U27/YHY/BhmtkViIF+2snH6/cYv4mBliSfWeihBgVhG/IgCI48z7leWLv
0/zFmOtzAgMBAAECggEADU9EIU/wZNnuE/jkCj2HzXsoKbG0CxIktxJV6+mOI+sC
WXNEb8+hMe1mYOmohjZyZWCZsba2pBbs3MxjYFA3lHAVWdQ/wNqToY6mc9Cb3fg9
/PbtOHRuNZL97JDf4pu0dbDobJTy2dxdlO7S4Gu6KTTGor6tljZ/ZSjU8OUgfk1R
wPma33f7z4M03ZzcM0u3i5D+4oD39hFMrNQITk8lv8u0Ha+C8VP6Sov8UKOQ4G2m
kyUs3SGLlmHOIkaIZ2+AfhLvk5b/WgreprObKYJww0PSzFjaIBIdfMBVNieI8aqW
1Qn2FDTras+afjJTTL9exrlP40XJqjvCQtd2O6UtYQKBgQDzo5eDUjGjBo/amOTg
gcgj2yH/sUs0j4Rs5rJ2oqFT45HrGP2JfhMUSlw4uyDFBbaoMzpYOr9S/a+zu+rs
fAZboXdkoD6HcsG29tfsVK+3ZWKlgLm4T2fP7PlxH7wyVqYIqjRKLIXxGYzFjOZO
y4SEoCk0KfxbXQZ5hW1YyoMHRQKBgQDJhffdD/qmjqbSQt7LcH5oeQzmtXYaXzvc
OQRmX6ICxDXdst7eZ1riHXyukkTpaODbEIW7mAP7mMejuxJvImLbZTvDEDWfapwP
gUEUonCQKrY6h14S1Z/CCAiZHkStJrxFRmbQ5b6RXcBgdpyTh4qj5BzrGTooNClC
NH3+/kVXVwKBgCToe2NhaDOSIuiykLmR74e/An+BlCr6Ms1shUyDhnz21HwQ5ReX
CbzhJudRMb2nB+yjFguXmrQvyhYoOYZpo2zuIPAVdmN+duoIqt0aVyQpL7Byt6+8
F7Xf6EnCzPezOKPHZPR3mjLT9AdZOOpm2kRdHuDQG3KbvQdbtxzkUMUhAoGBALNb
IHcHObXzUFXiXhgCTv78fZb3+d0O1V/y/w9+HdsIdkiSYfjfU+vbApT8aYizZyyR
T/TeHu1V1JjMbmOq3wEU4FODobX4VF0YVKvgxv4IhZch04A/0KgILl7YqZbR2s5t
EiTp1Onb3tP7vO8wuxuScoprMW+GvRHHVjwUYfKRAoGAST1MbnT/Wc3HIkI6qOiP
iFqpu4U7AJm9ym/Zc61auoSBKhkWRIcf0sIaQbkH3gOFUKKGmvZ8D2fOn1fco2z+
QXz1smGbGr3A2/scVwRYLef1F/XUHPr85vu0REEtLpizBNGD1D4iViAJk54yRGb2
sWkERQknCgvHIs2c40/YZOE=
-----END PRIVATE KEY-----)";

constexpr auto cert = R"(-----BEGIN CERTIFICATE-----
MIIDFTCCAf2gAwIBAgIUPx6k27O6Tf4me1RyBQ/FWhsn364wDQYJKoZIhvcNAQEL
BQAwGjEYMBYGA1UEAwwPdGxzd3JhcHBlcl90ZXN0MB4XDTIyMDIxNzE3NTMwN1oX
DTMyMDIxNTE3NTMwN1owGjEYMBYGA1UEAwwPdGxzd3JhcHBlcl90ZXN0MIIBIjAN
BgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAv8rx2Q1hT5wyUP9TQg75o9p96LBk
r/fh5dQmoLr+SB0sJ/F4oXBojx5pujRRDFNXWY4FFWmd/ZyJGmnVCPu3T+kijmMo
I7SZyaQjQ0SnbztwMc99YDvQ1Jznbu7p5+KtcnSGDOk6P3MFs7IWBcaBhBsCcyCq
fd2kV9KjG89x5VDFZaPbYMH5ZlOEJtZ2JLSVS27BrFHFTzAdyfhyau3IhhbO9CR9
jujgCEj3UstPpFIb9rvMzfH0TATEcZ+ema1uulco9Que7icaFvVPKBMflNu/2B2P
wYZrZFYiBftrJx+v3GL+JgZYkn1nooQYFYRvyIAiOPM+5Xli79P8xZjrcwIDAQAB
o1MwUTAdBgNVHQ4EFgQUvl4L7fVG2b4TxPbhBDvCT7BT924wHwYDVR0jBBgwFoAU
vl4L7fVG2b4TxPbhBDvCT7BT924wDwYDVR0TAQH/BAUwAwEB/zANBgkqhkiG9w0B
AQsFAAOCAQEABWB1D1XgMdBabNxxmGq7Y2iBxsonHjuVlASc8InSJHr/jFHjHvS9
y2gtBkQ9P28lIJROkrzXiYM5idyxdijOvwQLKTcJcH95N/h+LPRGvy8a2j2c01LZ
xfDPBOI2KLymnwJS+kQJSm6l5BJBaZxtfnLlgzTaDY1WOOSWmpw0YFS6rbLDrpU3
2Ue8SVlHRBxIID/RgIFcuASSCW+1gvIYDIfvZ9AcS29QPl1oDBoPXAzL8rWOChov
VfX6aXy77rZ1efGfLaWZD1yADp+bg033FkqpOf4PtZpixzbZyDmbh6hrvTuX/y4w
VsNtFCX7LLH/W4mSvkvIws1tm8OtphLn3A==
-----END CERTIFICATE-----)";

// Certificate with iPAddress SAN 127.0.0.1, no DNS name:
// openssl req -x509 -sha256 -nodes -newkey rsa:2048
//    -days 3650 -subj '/CN=tlswrapper_ip_test'
//    -addext 'subjectAltName=IP:127.0.0.1'
//    -keyout testing_ip.key -out testing_ip.crt
constexpr auto kIpKey = R"(-----BEGIN PRIVATE KEY-----
MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQCkQTWwH/Loc3vH
JpeOVWFzT5PLvA6A0udof94hOHTTBlG/l9GVhoLRliTpH+i8b8zzUvnWbXn+wH8x
iPydFt38vij4UQFs60cTqKvZ1YfIe0ppENcky9VSSoHjJPLbiuP5FDNTbwPKkFOy
UR7m9M3GePg/tcCR8c/SPZccy4sFtFM3JyDkTXDV1xa+YOX3YMo+WspkLJrSPfBm
SZVZWggk+NVU1kH3WAeNXq8XFg/dP+Cj5/+lxTV1HI8Uxux3II3VjZia+VwRvROw
hEq3vWGueCz7aJ+908vDFUXfosgaywigc2vuVBQZxlxlijZp+Ed1yotAh0/IV8Yl
nLianoRDAgMBAAECggEAAzh4GgT2WVJyWdxK2nKYH4+u4S7FxgbcnLLtIw+dUsnr
7mrGpDzn8b4U6TFD+fXjOd4loeuxmaoilFEQSvA42AzOdtf3xC/0y9Dh1bqXF/o6
4kZ/QWxxuVRWqaJ+1IkroSWhQACMPXuI+JUYmwSvyDV1AKLKrNHl9kRY4yqmhi0T
3sl1oeMhoZmFEMhRS/hyoJuCuK+Hc0gsrOrvE/mBzh7oqk8o/d2bX0Q9jj8A4DK3
N5zl57lFfjvHUYgDmePp+kDfLljg1RNivIT15gNEax+5J/EqpNIYf0GrMSXGQyxR
4rm0Z+/T0dqTOV263H+plOaMypSH+OsCVngO1nhniQKBgQDnkpSeBOLOAvwthoR0
5nwWKE2+kXblsbEtRV7mTxfcJGEMGzvOEwmcgNmDRJSuiOVZjBlbplFifttVN8SP
1vn5pFBoplZARMbciA4L6EAXPtsVOVlnH/eAUlcGOHlyg9PnoPMrqz842m0zYw7e
Y+sEzImRZQ/524XudBUQmqUQLwKBgQC1lMShrtp+0W4z3byM5k+RAxjvGJY0Ea7W
b0npoSbsIFN+3zEBIosiKLAKDo8aKswzWrkFfh9Pkvz7cfX70qaBbqEcMGRRZoSy
S8jW0nHZZjjUFt0ZimOAwv0dBmVq6rjCwdLm4gOSmFJfArCwob0oQG/awLTI/FzZ
MSb4+lkULQKBgA7i8GTcIYxmyrlOfXNaYb2255CJn2AStTYY0InzqbAAMrDpi0Wr
GaIS8miq3vf9WukPxY2Luo2fZBAtXph0lGtE8dpYXxEQmswQfv6q9nvIEaNipWmo
t2trX6bJuJzw9o1cXmV/Q7gu6ng0NP984t3THEDZg1Znk0uJ8NS5bEUHAoGAbC4+
2+j1qdqSYno3rGZGfymuQDyQuGLUnFLfYT6ulr1HoW3Nn1R6OhatksBLx5Y55Fqn
orsaYmk7KX8iwy4kHzbO66F1Ev4WDreR51Knm5MIRmt8vIuzbnI9JH68C2/eNcIO
KZn78OmpIYvTwtgJfyKswVJQIvIfSxK6mllkmt0CgYEA3uuDn3QcswKYmPFoeCZj
/F4LP0z5Tuey6g92q5ywEuEh1BI+R9rGIJ6DFgWy4Hfx7HVurYnbqWo8ghcgV6PJ
Equ5BmvItOQj6pmIAEBfZ5GaTCn31CuoivhfdQjGYsJaLRfUjj5AGTiE/AGt3/hq
fVy5YWwystjUtJ+x75/Q1S4=
-----END PRIVATE KEY-----)";

constexpr auto kIpCert = R"(-----BEGIN CERTIFICATE-----
MIIDLDCCAhSgAwIBAgIUI83BWf9UHgt8Q63C3CU5GlqMTLwwDQYJKoZIhvcNAQEL
BQAwHTEbMBkGA1UEAwwSdGxzd3JhcHBlcl9pcF90ZXN0MB4XDTI2MDgxODE5MDY0
MVoXDTM2MDgxNTE5MDY0MVowHTEbMBkGA1UEAwwSdGxzd3JhcHBlcl9pcF90ZXN0
MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEApEE1sB/y6HN7xyaXjlVh
c0+Ty7wOgNLnaH/eITh00wZRv5fRlYaC0ZYk6R/ovG/M81L51m15/sB/MYj8nRbd
/L4o+FEBbOtHE6ir2dWHyHtKaRDXJMvVUkqB4yTy24rj+RQzU28DypBTslEe5vTN
xnj4P7XAkfHP0j2XHMuLBbRTNycg5E1w1dcWvmDl92DKPlrKZCya0j3wZkmVWVoI
JPjVVNZB91gHjV6vFxYP3T/go+f/pcU1dRyPFMbsdyCN1Y2YmvlcEb0TsIRKt71h
rngs+2ifvdPLwxVF36LIGssIoHNr7lQUGcZcZYo2afhHdcqLQIdPyFfGJZy4mp6E
QwIDAQABo2QwYjAdBgNVHQ4EFgQUwtEHb/VNUSNfHGRdtz4t2XUqLAcwHwYDVR0j
BBgwFoAUwtEHb/VNUSNfHGRdtz4t2XUqLAcwDwYDVR0TAQH/BAUwAwEB/zAPBgNV
HREECDAGhwR/AAABMA0GCSqGSIb3DQEBCwUAA4IBAQAWXqRDJKtjxtlmc9EN5ZSn
gi6wPiyemvkfx5gnj1BXzIMrryvFAKQhk/CqYLEhpL4r0Gw3qEIjGtLxMfVtElKW
4Ho3Tp5GAxF3JFiHepwxeghvurFEUfdRtLfMWuKxU2c2IlGxdyOz0OILHe0hxzc/
mIDQ8uJ4H/+vVlQP6xuGJygShI9/OjnXtiqKMWi0rQW97Ad3HK7lEJEgOmnk/B95
d22pybozdK81o9NNzKKBItpfA9CEhtWyhrk55FGNLUw6D+TBNm06Di6ytXtFZa3g
lgiIEycj6F2WyG4y8N2nsWm68CiDZ67PY2DtLYKc0tDhCZE0qe/2FX8L3erixzEJ
-----END CERTIFICATE-----)";

// Certificate with iPAddress SAN 127.0.0.2 (wrong IP for IpAddressMismatchIsRejected):
// openssl req -x509 -sha256 -nodes -newkey rsa:2048
//    -days 3650 -subj '/CN=tlswrapper_ip_other'
//    -addext 'subjectAltName=IP:127.0.0.2'
//    -keyout testing_ip_other.key -out testing_ip_other.crt
constexpr auto kOtherIpKey = R"(-----BEGIN PRIVATE KEY-----
MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQC1nVzL/13Vcwz3
NQQ54TXH9SPwZSNPdt5IenUDH3TIyphQ1qjWwn1VRmrelYOamWMqVzw2Y6sAnCR2
YMm2YqbdiGEeeUoCIJgG33+I3ydo2mTPKcLcByLkSuCUvQsYmaM34rg58OP4dtwp
KkAZ9Zcj6DzRP3OBpleBo+AxMGMiLOJ42hWFHBo1Wfls349vw+ELq+ckqRwfmUvf
iKvbYSI9GPApf2Em4Wdkn8CkKjjiIIppnmxFiiXlT+M+Y7uq3tOSsgWKEGOnrRbd
3hQl7dLj89DxhBseL9Uiuw6FVg0GcVrkOkGdFPiPwueNfn4M1rM7VyvLCVjPbwui
12BPQxwlAgMBAAECggEAGA3068cRvlL7+WUh/2mLFkYrgaxfoieIFvjzNRvuO6cL
yA86cyF0+L24K22JrgkZZ5MA1GJclJrZwH0e0mOcHtTwqhjd+sym3igti+sknOBq
QD8TglGGp06cks68IMC+q8kBZhk4FKFnlSM1tMqAv36DyaI6Ega+adsS92jlhHHM
1pPq3P/NSxmMBJ8XOjqP0kYm1CdgvPVrmt7wNUp7GvCwwgo0t/SbVoe/19VMPWzI
9tloAQY8vTUw5Ta2cCaO/83WcahPwRwI9vKtRJy2oEcZqZ2bs6j+ibpaZv9VIzRk
vyOhdYmUIdnGJF3U6X1htwJq1ubdo+9SVu55b7f6IQKBgQDcP4Xg0/2unHWwjEik
HDhqbjq/SER8mY+HI3OZP1TU3iZ/2UvMhZ3dufk3botrAwdCWigwT1zKk6lgU3pd
/z4GxlrWKrZ/Nb4sj+hJTrDS4pWfbs4ewqeTwpC4bI9hDOGyf20L6LGfbtL+W+yW
O4z3z0sCvaZLTINQVneAmUo6IQKBgQDTGGpZTxbRQodHBY4KBpVoenNEzGyeZJi+
t5GYDiA2aduZODfOGwUyf41rcSVxBBayYiHl64nBaG9smiidaiA/DD2E/RNR7hCf
aNSsbuFrapULGROR7UjTk61BghuoNMQTBaBbR7kKTElAIA9ImB2zmFdIE3p35zXW
aLMtuC/JhQKBgQCebpd4ZiY6/9Ns/0yVuLMgZFCgHnUdiD0Fwgu6tiLoyTC6kO4E
ni00PT43kK57eP80zLPSJJSkKFoTr5j7msrchrz7CFik41z8ozw913w9Br8Io+Vj
nTR8ht4hu/3bmy+TfjRL98Ql4sumKyvh2c6KyDO2MgQ4cD6ZgMmP2TTa4QKBgGkT
aCyYb7UuNoQlwbQ/3rMo8KO4VgDp9hZI7dIQhfxP6R11nGGdlZKzZ0OqCIcfD+Uv
b8ww2FtLjtsySTFCGFcJ0r2V873+kIuo9OP4NYDwhswFaXZj9LJMeht3lii+SzNk
w5NsOjFkE7o1uyXZgj9Zf2jDOVzh3Cyj5TzGyBK5AoGAHaf9Y146TfXq5s7c+sDn
frXKTZ0oyrMfutSii2Uo/fecxG7m+ZBrhoxQLt6MjjrpGERAsCJmLe66uzLRhVNY
TcjK8iBoNXhBkjBqgJPrcw+sTrPBrlAptINweJ0yrMXyyIp3wSaohbmB73bcYyZt
IjG31+U0AUQ8Cun7B8G7ZhQ=
-----END PRIVATE KEY-----)";

constexpr auto kOtherIpCert = R"(-----BEGIN CERTIFICATE-----
MIIDLjCCAhagAwIBAgIUVxOyekbQ0lXE/3RygdK7L6xAWU8wDQYJKoZIhvcNAQEL
BQAwHjEcMBoGA1UEAwwTdGxzd3JhcHBlcl9pcF9vdGhlcjAeFw0yNjA4MTgxOTE0
MjhaFw0zNjA4MTUxOTE0MjhaMB4xHDAaBgNVBAMME3Rsc3dyYXBwZXJfaXBfb3Ro
ZXIwggEiMA0GCSqGSIb3DQEBAQUAA4IBDwAwggEKAoIBAQC1nVzL/13Vcwz3NQQ5
4TXH9SPwZSNPdt5IenUDH3TIyphQ1qjWwn1VRmrelYOamWMqVzw2Y6sAnCR2YMm2
YqbdiGEeeUoCIJgG33+I3ydo2mTPKcLcByLkSuCUvQsYmaM34rg58OP4dtwpKkAZ
9Zcj6DzRP3OBpleBo+AxMGMiLOJ42hWFHBo1Wfls349vw+ELq+ckqRwfmUvfiKvb
YSI9GPApf2Em4Wdkn8CkKjjiIIppnmxFiiXlT+M+Y7uq3tOSsgWKEGOnrRbd3hQl
7dLj89DxhBseL9Uiuw6FVg0GcVrkOkGdFPiPwueNfn4M1rM7VyvLCVjPbwui12BP
QxwlAgMBAAGjZDBiMB0GA1UdDgQWBBSC4KdSHqzu68gfUGNAFK0ug15vfDAfBgNV
HSMEGDAWgBSC4KdSHqzu68gfUGNAFK0ug15vfDAPBgNVHRMBAf8EBTADAQH/MA8G
A1UdEQQIMAaHBH8AAAIwDQYJKoZIhvcNAQELBQADggEBABjousHzLAwMVismF4nS
9owuKnHwa+tmNXASnyeEnKYZIJs2RNUdUPlP1byulzkS+bM0jfGBAodrOpYYsexU
T7ngozdO6wWG2KVsqnHIFtVHPt57VdFKSHDOB6a+VaXpbkNbMP5qUnn0WgZwrCPb
/3CDcwhYjFwQhfuZOcWrbf7gV6718GfpYR07hBCyKlHFNKJYaSA4qfnh9pVKdW9X
Ghdn1qWjXmgw5g5CrIn+oyWuhuaZAlJ05b/w4NYAZP6MvKaGjHnyyP/h8zMQPShU
3jr5ILQRWpyw+hcwJQW3q/mwWUOr8AfFc75cYGd20ctVBxkmkUHuAX7AGj7aique
D8w=
-----END CERTIFICATE-----)";

// Certificates for testing were generated via the following command:
// openssl req -x509 -sha256 -nodes -newkey rsa:2048
//    -days 3650 -subj '/CN=tlswrapper_test_other'
//    -keyout testing_priv.key -out testing_cert.crt
//
// NOTE: Ubuntu 20.04 requires RSA of at least 2048 length
constexpr auto other_key = R"(-----BEGIN PRIVATE KEY-----
MIIEvgIBADANBgkqhkiG9w0BAQEFAASCBKgwggSkAgEAAoIBAQDRXTl/iZajFxZa
uJpE3yykbFE/o2TYnPQX3LclfToXv6RQIAPjGvwrvBgH4m1I9PaYYpnHolnxEYDN
ur0VJutfkypdXKK9ONcVIx76N98z2hBA3u6XLSmorXu8wsHzgSBioEB1bjEYkvo3
tZooStDgvR/ghCuOXJI4K8qjdUd+T4VhWUeP6qS3KlAOxVqwtr2U5aN3gpJGlZQu
kJykUjQkQp1jcoW13EmYFnE2pRj3Ne3+TLDTVeM2smQf5dwL/eaesU6Yc+Mi8Q8G
tMxH5hzT14b/xG3Fc5nGPUK4Kt8Il/+Nry90UGyFVhnbLcel4i1Sh8QXLZZPeCGM
aJSCnB+7AgMBAAECggEBAJlXLkW7ABlzT2wiyNqomonSy69QfQwp6J2RipJqpaG/
Oxl0WWR83zUpDnC35lMJF5OEpB0TS8zEhRIpM1PKrZnSr7SxpH/yoZVZo9agFVpk
3IKmxRj0ew6QAZC/FE7ExHN3674Wdt8IxzsGR2I7acEww6gtJbmfE3kQmdoei752
LGQbRkNM+DTYYk2yZeCXUVkOqA2J/d4OAPnQyjAhkBRcKU71jF1Zc/IZTWBfgn5e
s4MX2T1KTnnawCBDWMW6oJS8gRRmRGwPkEFVRJ4K4V/kgEhn5wT2mokF+hHYMdo+
V41bqiquvl9j0SqhBnD6OAYQi32npCCf4ddRhlUZbAECgYEA79IhYYiX8uc5Ypnq
lNoR9VN+MAEyECnWrwNlf3obyVj68/KGusjFbljSy/rBSS6ShPQCeSRbzPS3j1B3
nbqZZy+ZUbviAbOpw2D4xN+ur7jVOxxhLjEuTP0lnuPJCFflMQtN5vfkhdcDG89h
YSRdm9MFcPXSysDHzoXgG1KXyB0CgYEA330WOM895a9tDKfxtVppznuZ9mJAEDwV
xQqloZjpnbTbeL3l2CMo2tgcZRjVoYtc1GFE8ke0ZGafujZ+qiGAn8dYCsQgFY+Z
PDKBSbGFQNhq6gcDbA33/Zkh3QvsDxUif5lRSSKEmXbYiTuoo9mUDQ8qKsb4T5v6
uMovOi0d77cCgYEAjlnncJJ4xzkS6gE8qhBrOnjN3UbIZanAAfB9LdbYaYLEq0rZ
SEPmVSKqNWPpmTvowrxoP2oih5z23D3CUsCxT/uEAW0JsULo0M1dvNadRTbscwLc
eGO+/PoCe7bv3GD37U2tdxzL69n9wWMuhU/ltJnkj/GKpskZkPAMX4t+Bs0CgYAf
ln+AkhIul6fzJP2t41SXIbM2NtbVNJjjG8kjWQiUCM8Idta4wOdyXx9MTsFLLvZ0
8jabg/UER9kFqdQnWcrjSnqwMt5SDdTbxEuvzc6Gxs/9ufYK3MKTboRxyNCZpSQW
IuZxTtatFjYu12bTmdoqKl2MZEkOf35lhfY848maawKBgACxJXDPWx/Ah4cT0LbN
XFdWxjSVMU2BHlO0rWy8oZwFaOH8cy+dYe1cdMh+nQLMNXXTY+nu4WditpLfURof
2GmF9LD5e6tUJw1rPLbKDVM5DXuO3ka0msRea4Y8Diaiql8eLytJhbMw12nE0B1g
LKaaQekBQ5eebwM3oRc68q0K
-----END PRIVATE KEY-----)";

constexpr auto other_cert = R"(-----BEGIN CERTIFICATE-----
MIIDITCCAgmgAwIBAgIUL5c8L0jabF9rZ2w383zGQmwcLZwwDQYJKoZIhvcNAQEL
BQAwIDEeMBwGA1UEAwwVdGxzd3JhcHBlcl90ZXN0X290aGVyMB4XDTIyMDIxNzEy
MjcxOVoXDTMyMDIxNTEyMjcxOVowIDEeMBwGA1UEAwwVdGxzd3JhcHBlcl90ZXN0
X290aGVyMIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEA0V05f4mWoxcW
WriaRN8spGxRP6Nk2Jz0F9y3JX06F7+kUCAD4xr8K7wYB+JtSPT2mGKZx6JZ8RGA
zbq9FSbrX5MqXVyivTjXFSMe+jffM9oQQN7uly0pqK17vMLB84EgYqBAdW4xGJL6
N7WaKErQ4L0f4IQrjlySOCvKo3VHfk+FYVlHj+qktypQDsVasLa9lOWjd4KSRpWU
LpCcpFI0JEKdY3KFtdxJmBZxNqUY9zXt/kyw01XjNrJkH+XcC/3mnrFOmHPjIvEP
BrTMR+Yc09eG/8RtxXOZxj1CuCrfCJf/ja8vdFBshVYZ2y3HpeItUofEFy2WT3gh
jGiUgpwfuwIDAQABo1MwUTAdBgNVHQ4EFgQU947UQygfsOw+udnjR3rywSlqnZIw
HwYDVR0jBBgwFoAU947UQygfsOw+udnjR3rywSlqnZIwDwYDVR0TAQH/BAUwAwEB
/zANBgkqhkiG9w0BAQsFAAOCAQEAZUrhuONUlLalvmtjaVEsNgoPErF8jPeLHHGA
9dVAvkaumbwacO5AYWbODRhC0NCdYTNAqLaQVA4utxZGI3Z2pQKxI+OnlCM+ws3z
Nrfh+E/6EJZblfqK7SBduPYlFxhkalQ19mi/R5E6p9EmBdV1sScR6Hsg3qSCpFbT
Z49kghXJ5KAS4jOB6SxClxbR5Tpc1E3khduX6aGau1VOkgPJxfdqHHqsyUc1RH/Z
3W6n4SmhCZxEpQzSQUw4YPIIpWuSUWUr7MS7TzGDdT4AgD0m5VLFbF2ca/Fsz2WW
v2R63aFo/UfQSQ4dhC0o2Vy74DyLwnO3pH8wudfBJ8/LX/Uz/A==
-----END CERTIFICATE-----)";

// Certificates for testing were generated via the following command:
// openssl req -x509 -sha256 -nodes -newkey rsa:2048
//    -days 3650 -subj '/CN=tlswrapper_test_other'
//    -keyout testing_priv.key -out testing_cert.crt
//
// intermediate certificate was generated by
// openssl x509 -req -in <(openssl req -new -key testing_priv.key -subj "/CN=intermediate_test") -CA testing_cert.crt
// -CAkey testing_priv.key -CAcreateserial -out intermediate_cert.crt -days 1825 -sha256 full chain generated by cat
// intermediate_cert.crt testing_cert.crt > fullchain.crt NOTE: Ubuntu 20.04 requires RSA of at least 2048 length

constexpr auto chain_private_key = R"(-----BEGIN PRIVATE KEY-----
MIIEvgIBADANBgkqhkiG9w0BAQEFAASCBKgwggSkAgEAAoIBAQCtQd5O3Zow01ZC
vbuUv9s7jm48KwSmVje+k887w/h5fNR+lah44owNw6P/7RQ4uMmgGPxtIxdkZNvI
p5TjBcqMWK3OP4ReG3c/Ak+A1b6NOC5KborngfO0K9uzV/9Pa53UfcWoqSyqcc91
G7zzDGuYHOs3FKk53fTNaRUYd5UMX8zZkTdTPpOJWDWZHIOYr6sgt7Py+NtVp70D
zS4/qIHD68oTjTYwp8DCQ3qljoTvSoYudKC+Xnm9lXnc2INJXmxYUFZBkq5vMczY
0mNFw4PNyEQyfyEOseaPFrAF/AWIiQWmYfe6M4gitc9Ct4cu7+VdLqDN3/D2bsbG
ceKzCbZzAgMBAAECggEAO56m+UyYeqS+0kin/A/pSR1CIcJL31Fb7WC/tzlAj828
8bJePvr2ZuYj0TWr97je6RCwDH4+1nU+jFXejiC4CoOZi5ef3SJmbnBFG3hyEfZ7
N3HCqte1HRLaj2SAnrvRnAWLtvZAQIbZdNsOsjRb8gRBjLq3YQpX6zd14u2DhLYB
vQxVfONtOGeUx/UUiss2MpJfrqoUoGVb+/onG1yAEbtWOs0Ig/dljopvcgkeCz9J
mB2MD5yv5a7sLBOcgyTpvE6ODgXzs+ZtS3TybGS+ld2rFrDlcInY1zXSP5iaW6Z5
lSUeolx5w1lVjRcc9WdybEOYpkV76EqX4v9XbGIxAQKBgQDUUX36l3YQDkBgZOvb
FnQaGUUAUiRenJedW5FMKWxBh2tXNUIa3aw7GtPhf4/8JLCaFrYF4WLkDfb0CfSY
wbunEjqa1Fa/CFmuagBHg6ClIiGX2/p9t2iQEEMZA+qjeAeFgfYy86e4t1oRn6iA
EED7j/7szqZvWrHtcv4Z9HP0YwKBgQDQ5xY0i+ouWJ7nGWEZ2A2arixL6KSAPIlm
NAPoYZGTWYXl259vCrJmnqCRpqtCLkCwhtFbDewPtf1PTWYLJUUWcjdljpuKfPpu
sIseA3CSRIfggW1X3A/txtscWZQhctie+jU9BFqiSaG/Mto+GdH4BFT4oUFKmfA/
J2rEKVyqsQKBgDoTCEhxAWQm4cj8Ed9dZuh0nQEXdsdCQd5S241fjzLlXaD++lPq
6l9IWUhG4hVv27ZqG+PD4I7Mmw3pYzQdWby7KbiL+CZMnGsup2DoShqhGVs2Wm/k
qP8u04uWHKoV/Mix4avSJcBKtqI3b5mH2J52pp4TcEbpId33JDXpPYZNAoGBAMif
5jd41+LCwXj4asTDNe2DsI8GUlXFzb8V3VrjuUdmBq4GCkw+Xa8oUNUQ2BCrEv11
vMJR0JAWG7x5fLLfjEZOUt154+9Qr8J2UmT0sLwIjOYT5ssmUTXucKf9b8Hf5iJn
8ZE0CUcqp+hUEjzp1zj2EBTn6SiYRp6gYG0bvB9BAoGBANLAq1ZJw7JsZ6rCvduA
GgdtFZePPol1/iQX7YXgP0jP1i3gqRKa7M621u8Hunl5BAqQ/1fu/7qAExzDcmkn
OmJhJDUFdNcQ6+4LCpj5JVed/J1Tnh8vUaRbYV+9l0y5WolcuAY+hfJuB4K0mUXL
11/L+DCO5OYM9ud/kl+ttDWj
-----END PRIVATE KEY-----)";

constexpr auto cert_chain = R"(-----BEGIN CERTIFICATE-----
MIIC5TCCAc2gAwIBAgIUEAEQSbPfQymprdTsER15SJz+eaowDQYJKoZIhvcNAQEL
BQAwGjEYMBYGA1UEAwwPdGxzd3JhcHBlcl90ZXN0MB4XDTI1MDEwNDExMjgzMFoX
DTMwMDEwMzExMjgzMFowHDEaMBgGA1UEAwwRaW50ZXJtZWRpYXRlX3Rlc3QwggEi
MA0GCSqGSIb3DQEBAQUAA4IBDwAwggEKAoIBAQCtQd5O3Zow01ZCvbuUv9s7jm48
KwSmVje+k887w/h5fNR+lah44owNw6P/7RQ4uMmgGPxtIxdkZNvIp5TjBcqMWK3O
P4ReG3c/Ak+A1b6NOC5KborngfO0K9uzV/9Pa53UfcWoqSyqcc91G7zzDGuYHOs3
FKk53fTNaRUYd5UMX8zZkTdTPpOJWDWZHIOYr6sgt7Py+NtVp70DzS4/qIHD68oT
jTYwp8DCQ3qljoTvSoYudKC+Xnm9lXnc2INJXmxYUFZBkq5vMczY0mNFw4PNyEQy
fyEOseaPFrAF/AWIiQWmYfe6M4gitc9Ct4cu7+VdLqDN3/D2bsbGceKzCbZzAgMB
AAGjITAfMB0GA1UdDgQWBBQBq2+OTbGp4TvtWVkYe4LfWybT+jANBgkqhkiG9w0B
AQsFAAOCAQEAYaebsazdrABtiJF+FmLwmX9RJkLBxf4cxuSHzhieNeOSyVecCAmF
eJ1/4VKSWpDKfIk6pG8CWFO3EUCkytCof/idlbTqoYZ/WckzsYGrzxPTGSLw1Oen
/vnDFEE6cnIqJEB6v3LzfQrLBXr57+I7/SvpSGin9DuxfTQplNAt8lxDuiwJZz0+
IrzRwLB9HzXo8xvG9v88L35SW8SwWds6R5hjpZ928qOP5JbosI6ccQ6fgu8hSy5D
H9ZIE4FyGrLTbA1reSjT43yBYBzX0H4JsQnzGjbraGk5HYLFETVKbCYurYo+4Rl5
sYDUeR5wwfcKZCH43JERoG4DVI7yIKIzZQ==
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIIDFTCCAf2gAwIBAgIUXOIkjRBGF8HhB43My6tlrFcOoJcwDQYJKoZIhvcNAQEL
BQAwGjEYMBYGA1UEAwwPdGxzd3JhcHBlcl90ZXN0MB4XDTI1MDEwNDExMTMxMVoX
DTM1MDEwMjExMTMxMVowGjEYMBYGA1UEAwwPdGxzd3JhcHBlcl90ZXN0MIIBIjAN
BgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEArUHeTt2aMNNWQr27lL/bO45uPCsE
plY3vpPPO8P4eXzUfpWoeOKMDcOj/+0UOLjJoBj8bSMXZGTbyKeU4wXKjFitzj+E
Xht3PwJPgNW+jTguSm6K54HztCvbs1f/T2ud1H3FqKksqnHPdRu88wxrmBzrNxSp
Od30zWkVGHeVDF/M2ZE3Uz6TiVg1mRyDmK+rILez8vjbVae9A80uP6iBw+vKE402
MKfAwkN6pY6E70qGLnSgvl55vZV53NiDSV5sWFBWQZKubzHM2NJjRcODzchEMn8h
DrHmjxawBfwFiIkFpmH3ujOIIrXPQreHLu/lXS6gzd/w9m7GxnHiswm2cwIDAQAB
o1MwUTAdBgNVHQ4EFgQUAatvjk2xqeE77VlZGHuC31sm0/owHwYDVR0jBBgwFoAU
Aatvjk2xqeE77VlZGHuC31sm0/owDwYDVR0TAQH/BAUwAwEB/zANBgkqhkiG9w0B
AQsFAAOCAQEAOs+WfsO7k2zZS3CMAOHwxZzXy9PvdCzZFzJfjkKRh22zjZ1dmf8f
dlMGPqAENae3zuUd4ErFztNg6bGKW66j5JCQvfdqrj2XUUpTuJJWVcsvtxamDFz8
2h2+ky35xop4GLv3E9BPZvXSZ4wwiFbehI79tPwz3Qn4rsaowxM+bhMIgf+Wt4hS
nyLZGLR3MYH5wY6kCErZobxlXukvxS/+RTobvyo/9wbKjx1qaOXfuMKsFK3hpYzq
uwddqXEoNvE0VFCib7dsBnBUEeKhnVioD0vpDfvrCLNTm8VOg3xVz902WNnpgSdu
ud5lWYZNZ6ygIOvwFz1VST30jT4Lj3Bmrg==
-----END CERTIFICATE-----)";
constexpr auto kShortTimeout = std::chrono::milliseconds{10};

void Tests2Servers2Clients(const crypto::SslCtx& ssl_ctx1, const crypto::SslCtx& ssl_ctx2) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);
    auto [other_server, other_client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline, &ssl_ctx1](auto&& server) {
            auto tls_server =
                io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx1, test_deadline);
            EXPECT_EQ(1, tls_server.SendAll("1", 1, test_deadline));
            char c = 0;
            EXPECT_EQ(1, tls_server.RecvSome(&c, 1, test_deadline));
            EXPECT_EQ('2', c);

            auto raw_server = tls_server.StopTls(test_deadline);
            EXPECT_EQ(1, raw_server.SendAll("3", 1, test_deadline));
            EXPECT_EQ(1, raw_server.RecvSome(&c, 1, test_deadline));
            EXPECT_EQ('4', c);
        },
        std::move(server)
    );

    auto other_server_task = engine::AsyncNoTracing(
        [test_deadline, &ssl_ctx2](auto&& server) {
            auto tls_server =
                io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx2, test_deadline);
            EXPECT_EQ(1, tls_server.SendAll("5", 1, test_deadline));
            char c = 0;
            EXPECT_EQ(1, tls_server.RecvSome(&c, 1, test_deadline));
            EXPECT_EQ('6', c);

            auto raw_server = tls_server.StopTls(test_deadline);
            EXPECT_EQ(1, raw_server.SendAll("7", 1, test_deadline));
            EXPECT_EQ(1, raw_server.RecvSome(&c, 1, test_deadline));
            EXPECT_EQ('8', c);
        },
        std::move(other_server)
    );

    auto other_client_task = engine::AsyncNoTracing(
        [test_deadline](auto&& client) {
            auto tls_client = io::TlsWrapper::StartTlsClient(std::forward<decltype(client)>(client), {}, test_deadline);
            char c = 0;
            EXPECT_EQ(1, tls_client.RecvSome(&c, 1, test_deadline));
            EXPECT_EQ('5', c);
            EXPECT_EQ(1, tls_client.SendAll("6", 1, test_deadline));
            auto raw_client = tls_client.StopTls(test_deadline);
            EXPECT_EQ(1, raw_client.RecvSome(&c, 1, test_deadline));
            EXPECT_EQ('7', c);
            EXPECT_EQ(1, raw_client.SendAll("8", 1, test_deadline));
        },
        std::move(other_client)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);
    char c = 0;
    EXPECT_EQ(1, tls_client.RecvSome(&c, 1, test_deadline));
    EXPECT_EQ('1', c);
    EXPECT_EQ(1, tls_client.SendAll("2", 1, test_deadline));
    auto raw_client = tls_client.StopTls(test_deadline);
    EXPECT_EQ(1, raw_client.RecvSome(&c, 1, test_deadline));
    EXPECT_EQ('3', c);
    EXPECT_EQ(1, raw_client.SendAll("4", 1, test_deadline));

    server_task.Get();
    other_server_task.Get();
    other_client_task.Get();
}

}  // namespace

UTEST(TlsWrapper, InitListSmall) {
    const std::string string_a(16, 'a');
    const std::string string_b(32, 'b');
    const std::string string_c(16, 'c');
    const std::string string_d(64, 'd');
    const engine::io::IoData data_a{string_a.data(), string_a.size()};
    const engine::io::IoData data_b{string_b.data(), string_b.size()};
    const engine::io::IoData data_c{string_c.data(), string_c.size()};
    const engine::io::IoData data_d{string_d.data(), string_d.size()};
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(deadline);

    auto server_task = utils::Async(
        "tls-server",
        [deadline, data_a, data_b, data_c, data_d](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(cert_chain),
                crypto::PrivateKey::LoadFromString(chain_private_key)
            );
            auto tls_server = io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, deadline);
            if (tls_server.WriteAll({data_a, data_b, data_c, data_d}, deadline) !=
                data_a.len + data_b.len + data_c.len + data_d.len)
            {
                throw std::runtime_error("Couldn't send data");
            }
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, deadline);
    std::vector<char> buffer(data_a.len + data_b.len + data_c.len + data_d.len);
    const auto bytes_rcvd = tls_client.RecvAll(buffer.data(), buffer.size(), deadline);

    server_task.Get();
    const std::string result(buffer.data(), bytes_rcvd);
    EXPECT_EQ(result, string_a + string_b + string_c + string_d);
}

UTEST(TlsWrapper, InitListLarge) {
    const std::string string_a(2'048, 'a');
    const std::string string_b(2'048, 'b');
    const std::string string_c(4'096, 'c');
    const std::string string_d(8'192, 'd');
    const engine::io::IoData data_a{string_a.data(), string_a.size()};
    const engine::io::IoData data_b{string_b.data(), string_b.size()};
    const engine::io::IoData data_c{string_c.data(), string_c.size()};
    const engine::io::IoData data_d{string_d.data(), string_d.size()};
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(deadline);

    auto server_task = utils::Async(
        "tls-server",
        [deadline, data_a, data_b, data_c, data_d](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(cert),
                crypto::PrivateKey::LoadFromString(key)
            );
            auto tls_server = io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, deadline);
            if (tls_server.WriteAll({data_a, data_b, data_c, data_d}, deadline) !=
                data_a.len + data_b.len + data_c.len + data_d.len)
            {
                throw std::runtime_error("Couldn't send data");
            }
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, deadline);
    std::vector<char> buffer(data_a.len + data_b.len + data_c.len + data_d.len);
    const auto bytes_rcvd = tls_client.RecvAll(buffer.data(), buffer.size(), deadline);

    server_task.Get();
    const std::string result(buffer.data(), bytes_rcvd);
    EXPECT_EQ(result, string_a + string_b + string_c + string_d);
}

UTEST(TlsWrapper, InitListSmallThenLarge) {
    const std::string string_small(512, 'a');
    const std::string string_large(32'768, 'b');
    const engine::io::IoData data_small{string_small.data(), string_small.size()};
    const engine::io::IoData data_large{string_large.data(), string_large.size()};
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(deadline);

    auto server_task = utils::Async(
        "tls-server",
        [deadline, data_small, data_large](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(cert),
                crypto::PrivateKey::LoadFromString(key)
            );
            auto tls_server = io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, deadline);
            if (tls_server.WriteAll({data_small, data_small, data_small, data_small, data_large}, deadline) !=
                data_small.len * 4 + data_large.len)
            {
                throw std::runtime_error("Couldn't send data");
            }
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, deadline);
    std::vector<char> buffer(data_small.len * 4 + data_large.len);
    auto bytes_rcvd = tls_client.RecvAll(buffer.data(), buffer.size(), deadline);

    server_task.Get();
    const std::string result(buffer.data(), bytes_rcvd);
    EXPECT_EQ(result, string_small + string_small + string_small + string_small + string_large);
}

UTEST_MT(TlsWrapper, Smoke, 2) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            try {
                crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                    crypto::LoadCertificatesChainFromString(cert),
                    crypto::PrivateKey::LoadFromString(key)
                );
                auto tls_server =
                    io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline);
                EXPECT_EQ(1, tls_server.SendAll("1", 1, test_deadline));
                char c = 0;
                EXPECT_EQ(1, tls_server.RecvSome(&c, 1, test_deadline));
                EXPECT_EQ('2', c);

                auto raw_server = tls_server.StopTls(test_deadline);
                EXPECT_EQ(1, raw_server.SendAll("3", 1, test_deadline));
                EXPECT_EQ(1, raw_server.RecvSome(&c, 1, test_deadline));
                EXPECT_EQ('4', c);
            } catch (const std::exception& e) {
                LOG_ERROR() << e;
                FAIL() << e.what();
            }
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);
    char c = 0;
    EXPECT_EQ(1, tls_client.RecvSome(&c, 1, test_deadline));
    EXPECT_EQ('1', c);
    EXPECT_EQ(1, tls_client.SendAll("2", 1, test_deadline));
    auto raw_client = tls_client.StopTls(test_deadline);
    EXPECT_EQ(1, raw_client.RecvSome(&c, 1, test_deadline));
    EXPECT_EQ('3', c);
    EXPECT_EQ(1, raw_client.SendAll("4", 1, test_deadline));

    server_task.Get();
}

UTEST_MT(TlsWrapper, DocTest, 2) {
    static constexpr std::string_view kData = "hello world";
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    /// [TLS wrapper usage]
    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(deadline);

    auto server_task = utils::Async(
        "tls-server",
        [deadline](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(cert),
                crypto::PrivateKey::LoadFromString(key)
            );
            auto tls_server = io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, deadline);
            if (tls_server.SendAll(kData.data(), kData.size(), deadline) != kData.size()) {
                throw std::runtime_error("Couldn't send data");
            }
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, deadline);
    std::vector<char> buffer(kData.size());
    const auto bytes_rcvd = tls_client.RecvAll(buffer.data(), buffer.size(), deadline);
    /// [TLS wrapper usage]

    server_task.Get();
    const std::string_view result(buffer.data(), bytes_rcvd);
    EXPECT_EQ(result, kData.substr(0, result.size()));
}

UTEST(TlsWrapper, Move) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            try {
                crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                    crypto::LoadCertificatesChainFromString(cert),
                    crypto::PrivateKey::LoadFromString(key)
                );
                auto tls_server =
                    io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline);
                engine::AsyncNoTracing(
                    [test_deadline](auto&& tls_server) {
                        EXPECT_EQ(1, tls_server.SendAll("1", 1, test_deadline));
                        char c = 0;
                        EXPECT_EQ(1, tls_server.RecvSome(&c, 1, test_deadline));
                        EXPECT_EQ('2', c);
                    },
                    std::move(tls_server)
                )
                    .Get();
            } catch (const std::exception& e) {
                LOG_ERROR() << e;
                FAIL() << e.what();
            }
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);

    engine::AsyncNoTracing(
        [test_deadline](auto&& tls_client) {
            char c = 0;
            EXPECT_EQ(1, tls_client.RecvSome(&c, 1, test_deadline));
            EXPECT_EQ('1', c);
            EXPECT_EQ(1, tls_client.SendAll("2", 1, test_deadline));
        },
        std::move(tls_client)
    )
        .Get();

    server_task.Get();
}

UTEST(TlsWrapper, ConnectTimeout) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);
    EXPECT_THROW(
        static_cast<void>(io::TlsWrapper::StartTlsClient(std::move(client), {}, Deadline::FromDuration(kShortTimeout))),
        io::IoTimeout
    );

    crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
        crypto::LoadCertificatesChainFromString(cert),
        crypto::PrivateKey::LoadFromString(key)
    );
    EXPECT_THROW(
        static_cast<
            void>(io::TlsWrapper::StartTlsServer(std::move(server), ssl_ctx, Deadline::FromDuration(kShortTimeout))),
        io::IoException
    );
}

UTEST_MT(TlsWrapper, IoTimeout, 2) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    engine::SingleConsumerEvent timeout_happened;
    auto server_task = engine::AsyncNoTracing(
        [test_deadline, &timeout_happened](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(cert),
                crypto::PrivateKey::LoadFromString(key)
            );
            auto tls_server =
                io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline);
            char c = 0;
            UEXPECT_THROW(
                static_cast<void>(tls_server.RecvSome(&c, 1, Deadline::FromDuration(kShortTimeout))),
                io::IoTimeout
            );
            timeout_happened.Send();
        // OpenSSL 1.0 always breaks the channel here. Please update.
#if OPENSSL_VERSION_NUMBER >= 0x010100000L
            EXPECT_EQ(1, tls_server.RecvSome(&c, 1, test_deadline));
            EXPECT_EQ('1', c);
#endif
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);
    ASSERT_TRUE(timeout_happened.WaitForEventUntil(test_deadline));
    // see above
#if OPENSSL_VERSION_NUMBER >= 0x010100000L
    EXPECT_EQ(1, tls_client.SendAll("1", 1, test_deadline));
#endif
    server_task.Get();
}

UTEST(TlsWrapper, Cancel) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(cert),
                crypto::PrivateKey::LoadFromString(key)
            );
            auto tls_server =
                io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline);
            char c = 0;
            UEXPECT_THROW(static_cast<void>(tls_server.RecvSome(&c, 1, test_deadline)), io::IoInterrupted);
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);

    engine::Yield();
    server_task.SyncCancel();
}

UTEST_MT(TlsWrapper, CertKeyMismatch, 2) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            UEXPECT_THROW(
                crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                    crypto::LoadCertificatesChainFromString(cert),
                    crypto::PrivateKey::LoadFromString(other_key)
                );
                static_cast<
                    void>(io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline)
                ),
                crypto::CryptoException
            );
        },
        std::move(server)
    );

    EXPECT_THROW(
        static_cast<void>(io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline)),
        std::exception  // Could be engine::io::TlsException or engine::io::IoSystemError
    );
    server_task.Get();
}

UTEST_MT(TlsWrapper, NonTlsClient, 2) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            UEXPECT_THROW(
                crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                    crypto::LoadCertificatesChainFromString(cert),
                    crypto::PrivateKey::LoadFromString(other_key)
                );
                static_cast<
                    void>(io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline)
                ),
                crypto::CryptoException
            );
        },
        std::move(server)
    );

    EXPECT_EQ(5, client.SendAll("hello", 5, test_deadline));
    server_task.Get();
}

UTEST_MT(TlsWrapper, NonTlsServer, 2) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) { EXPECT_EQ(5, server.SendAll("hello", 5, test_deadline)); },
        std::move(server)
    );

    EXPECT_THROW(
        static_cast<void>(io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline)),
        io::IoException
    );
    server_task.Get();
}

UTEST_MT(TlsWrapper, DoubleSmoke, 4) {
    crypto::SslCtx ssl_ctx1 = crypto::SslCtx::CreateServerTlsContext(
        crypto::LoadCertificatesChainFromString(cert),
        crypto::PrivateKey::LoadFromString(key)
    );
    crypto::SslCtx ssl_ctx2 = crypto::SslCtx::CreateServerTlsContext(
        crypto::LoadCertificatesChainFromString(other_cert),
        crypto::PrivateKey::LoadFromString(other_key)
    );
    Tests2Servers2Clients(ssl_ctx1, ssl_ctx2);
}

UTEST_MT(TlsWrapper, DoubleSmokeSameCtx, 4) {
    crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
        crypto::LoadCertificatesChainFromString(cert),
        crypto::PrivateKey::LoadFromString(key)
    );
    Tests2Servers2Clients(ssl_ctx, ssl_ctx);
}

UTEST_MT(TlsWrapper, SmokeSameCtxTorture, 4) {
    crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
        crypto::LoadCertificatesChainFromString(cert),
        crypto::PrivateKey::LoadFromString(key)
    );

    constexpr unsigned kTasksCount = 30;
    std::vector<engine::TaskWithResult<void>> tasks;
    tasks.reserve(kTasksCount);
    for (unsigned i = 0; i < kTasksCount; ++i) {
        tasks.push_back(engine::AsyncNoTracing(&Tests2Servers2Clients, std::ref(ssl_ctx), std::ref(ssl_ctx)));
    }

    engine::GetAll(tasks);
}

UTEST(TlsWrapper, ClientSendsSniWithoutServerVerification) {
    constexpr auto kServerName = "service.example";
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    TcpListener listener;
    auto [server, client] = listener.MakeSocketPair(deadline);

    auto server_task = engine::AsyncNoTracing([&] {
        bool received_sni = false;
        const auto context = crypto::SslCtx::CreateServerTlsContext(
            crypto::LoadCertificatesChainFromString(cert),
            crypto::PrivateKey::LoadFromString(key)
        );
        auto* ctx = static_cast<SSL_CTX*>(context.GetRawSslCtx());
        SSL_CTX_set_tlsext_servername_arg(ctx, &received_sni);
        SSL_CTX_set_tlsext_servername_callback(ctx, +[](SSL* ssl, int*, void* arg) {
            const auto* name = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
            *static_cast<bool*>(arg) = name && std::string_view{name} == kServerName;
            return SSL_TLSEXT_ERR_OK;
        });
        auto tls_server = io::TlsWrapper::StartTlsServer(std::move(server), context, deadline);
        return received_sni;
    });

    const auto context = crypto::SslCtx::CreateClientTlsContext({});
    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), kServerName, context, deadline);
    EXPECT_TRUE(server_task.Get());
}

UTEST(TlsWrapper, IpAddressAsServerName) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(kIpCert),
                crypto::PrivateKey::LoadFromString(kIpKey)
            );
            auto tls_server =
                io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline);
            char c = 0;
            EXPECT_EQ(1, tls_server.RecvSome(&c, 1, test_deadline));
            EXPECT_EQ('1', c);
        },
        std::move(server)
    );

    const auto client_cert = crypto::Certificate::LoadFromString(kIpCert);
    const auto client_key = crypto::PrivateKey::LoadFromString(kIpKey);
    // Trusted cert with iPAddress SAN 127.0.0.1 and no DNS name. set1_host(IP)
    // would reject it; set1_ip_asc must accept it.
    auto tls_client = io::TlsWrapper::StartTlsClient(
        std::move(client),
        "127.0.0.1",
        client_cert,
        client_key,
        test_deadline,
        {client_cert}
    );
    EXPECT_EQ(1, tls_client.SendAll("1", 1, test_deadline));
    server_task.Get();
}

UTEST(TlsWrapper, IpAddressMismatchIsRejected) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(kOtherIpCert),
                crypto::PrivateKey::LoadFromString(kOtherIpKey)
            );
            static_cast<
                void>(io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline));
        },
        std::move(server)
    );

    const auto client_cert = crypto::Certificate::LoadFromString(kOtherIpCert);
    const auto client_key = crypto::PrivateKey::LoadFromString(kOtherIpKey);
    // Trusted cert with iPAddress SAN 127.0.0.2: handshake must fail because
    // the client verifies 127.0.0.1 (SSL_VERIFY_PEER + set1_ip_asc).
    UEXPECT_THROW(
        static_cast<void>(io::TlsWrapper::StartTlsClient(
            std::move(client),
            "127.0.0.1",
            client_cert,
            client_key,
            test_deadline,
            {client_cert}
        )),
        io::TlsException
    );
    UEXPECT_THROW(server_task.Get(), io::TlsException);
}

UTEST(TlsWrapper, HostnameMismatchIsRejected) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(cert),
                crypto::PrivateKey::LoadFromString(key)
            );
            static_cast<
                void>(io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline));
        },
        std::move(server)
    );

    const auto client_cert = crypto::Certificate::LoadFromString(cert);
    const auto client_key = crypto::PrivateKey::LoadFromString(key);
    // Trusted cert with DNS CN tlswrapper_test: handshake must fail because
    // the DNS name is checked (SSL_VERIFY_PEER + set1_host).
    UEXPECT_THROW(
        static_cast<void>(io::TlsWrapper::StartTlsClient(
            std::move(client),
            "clickhouse.example.com",
            client_cert,
            client_key,
            test_deadline,
            {client_cert}
        )),
        io::TlsException
    );
    UEXPECT_THROW(server_task.Get(), io::TlsException);
}

UTEST(TlsWrapper, InvalidSocket) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    UEXPECT_THROW(static_cast<void>(io::TlsWrapper::StartTlsClient({}, {}, test_deadline)), io::TlsException);
    crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
        crypto::LoadCertificatesChainFromString(cert),
        crypto::PrivateKey::LoadFromString(key)
    );
    UEXPECT_THROW(static_cast<void>(io::TlsWrapper::StartTlsServer({}, ssl_ctx, test_deadline)), io::TlsException);
}

UTEST(TlsWrapper, PeerShutdown) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            try {
                crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                    crypto::LoadCertificatesChainFromString(cert),
                    crypto::PrivateKey::LoadFromString(key)
                );
                auto tls_server =
                    io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline);
                char c = 0;
                // Get a non-fatal error on the channel
                EXPECT_THROW(
                    [[maybe_unused]] const auto
                        ret = tls_server.RecvAll(&c, 1, engine::Deadline::FromDuration(std::chrono::milliseconds{1})),
                    io::IoTimeout
                );
                ASSERT_EQ(1, tls_server.SendAll(&c, 1, test_deadline));
                EXPECT_EQ(0, tls_server.RecvSome(&c, 1, test_deadline));
            } catch (const std::exception& e) {
                LOG_ERROR() << e;
                FAIL() << e.what();
            }
        },
        std::move(server)
    );

    {
        auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);
        char c = 0;
        ASSERT_EQ(1, tls_client.RecvAll(&c, 1, test_deadline));
        // destroy the wrapper causing an unidirectional shutdown
    }

    server_task.Get();
}

UTEST(TlsWrapper, WriteOnlyClientShutdownSmoke) {
    constexpr std::size_t kPayloadSize = 64 * 1024;
    const std::string payload(kPayloadSize, 'x');
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    TcpListener listener;
    auto [server, client] = listener.MakeSocketPair(deadline);
    engine::SingleConsumerEvent server_connected;
    engine::SingleConsumerEvent client_finished;
    auto server_task = engine::AsyncNoTracing([&] {
        const auto ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
            crypto::LoadCertificatesChainFromString(cert),
            crypto::PrivateKey::LoadFromString(key)
        );
        auto tls_server = io::TlsWrapper::StartTlsServer(std::move(server), ssl_ctx, deadline);
        server_connected.Send();
        ASSERT_TRUE(client_finished.WaitForEventUntil(deadline));
        std::string received(payload.size(), '\0');
        [[maybe_unused]] const auto bytes_received = tls_server.RecvAll(received.data(), received.size(), deadline);
        char trailing_byte{};
        [[maybe_unused]] const auto
            trailing_bytes_received = tls_server.RecvSome(&trailing_byte, sizeof(trailing_byte), deadline);
    });
    {
        auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, deadline);
        ASSERT_TRUE(server_connected.WaitForEventUntil(deadline));
        [[maybe_unused]] const auto bytes_sent = tls_client.SendAll(payload.data(), payload.size(), deadline);
    }
    client_finished.Send();
    try {
        server_task.Get();
    } catch (const io::IoException&) {
    }
}

UTEST(TlsWrapper, PeerDisconnect) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            try {
                crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                    crypto::LoadCertificatesChainFromString(cert),
                    crypto::PrivateKey::LoadFromString(key)
                );
                auto tls_server =
                    io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline);
                char c = 0;
                // Get a non-fatal error on the channel
                EXPECT_THROW(
                    [[maybe_unused]] const auto
                        ret = tls_server.RecvAll(&c, 1, engine::Deadline::FromDuration(std::chrono::milliseconds{1})),
                    io::IoTimeout
                );
                ASSERT_EQ(1, tls_server.SendAll(&c, 1, test_deadline));
                EXPECT_THROW(
                    [[maybe_unused]] const auto ret = tls_server.RecvAll(&c, 1, test_deadline),
                    io::TlsException
                );
            } catch (const std::exception& e) {
                LOG_ERROR() << e;
                FAIL() << e.what();
            }
        },
        std::move(server)
    );

    {
        const auto client_fd = client.Fd();
        auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);
        char c = 0;
        ASSERT_EQ(1, tls_client.RecvAll(&c, 1, test_deadline));
        // disconnect the underlying socket without shutting down the channel
        ::shutdown(client_fd, SHUT_RDWR);
    }

    server_task.Get();
}

UTEST(TlsWrapper, RecvNoblock) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            try {
                crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                    crypto::LoadCertificatesChainFromString(cert),
                    crypto::PrivateKey::LoadFromString(key)
                );
                auto tls_server = io::TlsWrapper::StartTlsServer(
                    std::forward<decltype(server)>(server),
                    std::move(ssl_ctx),
                    test_deadline
                );
                EXPECT_EQ(1, tls_server.SendAll("1", 1, test_deadline));

                char c = 0;
                std::optional<size_t> read_bytes;
                while (true) {
                    read_bytes = tls_server.RecvNoblock(&c, 1);
                    if (read_bytes.has_value()) {
                        EXPECT_EQ(1, read_bytes.value());
                        EXPECT_EQ('2', c);
                        return;
                    }

                    ASSERT_FALSE(test_deadline.IsReached());
                }
            } catch (const std::exception& e) {
                LOG_ERROR() << e;
                FAIL() << e.what();
            }
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);

    char c = 0;
    auto read_bytes = tls_client.RecvAll(&c, 1, test_deadline);
    EXPECT_EQ(1, read_bytes);
    EXPECT_EQ('1', c);

    EXPECT_EQ(1, tls_client.SendAll("2", 1, test_deadline));
    server_task.Get();
}

UTEST(TlsWrapper, RecvNoblockNoData) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            try {
                crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                    crypto::LoadCertificatesChainFromString(cert),
                    crypto::PrivateKey::LoadFromString(key)
                );
                auto tls_server =
                    io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline);

                char server_char = 0;

                // Test that the call does not block if there is no data
                const auto read_bytes = tls_server.RecvNoblock(&server_char, 1);
                ASSERT_FALSE(read_bytes.has_value());
                EXPECT_EQ(1, tls_server.SendAll("1", 1, test_deadline));
            } catch (const std::exception& e) {
                LOG_ERROR() << e;
                FAIL() << e.what();
            }
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);

    char c = 0;
    auto read_bytes = tls_client.RecvAll(&c, 1, test_deadline);
    EXPECT_EQ(1, read_bytes);
    EXPECT_EQ('1', c);

    // Test that the call does not block if there is no data or remote closed the socket
    ASSERT_EQ(tls_client.RecvNoblock(&c, 1).value_or(0), 0);

    server_task.Get();
}

UTEST_MT(TlsWrapper, ConcurrentRecvAndSend, 4) {
    static constexpr std::size_t kMessageSize = 64 * 1024;
    static constexpr int kMessages = 16;
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    // Echoes each message only after receiving it completely, so the client reader
    // gets data only if the client writer makes progress while the reader is blocked.
    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(cert),
                crypto::PrivateKey::LoadFromString(key)
            );
            auto tls_server =
                io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline);
            std::string message(kMessageSize, '\0');
            for (int i = 0; i < kMessages; ++i) {
                ASSERT_EQ(kMessageSize, tls_server.RecvAll(message.data(), message.size(), test_deadline));
                ASSERT_EQ(kMessageSize, tls_server.SendAll(message.data(), message.size(), test_deadline));
            }
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);

    auto reader_task = engine::AsyncNoTracing([&tls_client, test_deadline] {
        std::string message(kMessageSize, '\0');
        for (int i = 0; i < kMessages; ++i) {
            ASSERT_EQ(kMessageSize, tls_client.RecvAll(message.data(), message.size(), test_deadline));
            EXPECT_EQ(std::string::npos, message.find_first_not_of(static_cast<char>('a' + i)));
        }
    });

    for (int i = 0; i < kMessages; ++i) {
        const std::string message(kMessageSize, static_cast<char>('a' + i));
        ASSERT_EQ(kMessageSize, tls_client.SendAll(message.data(), message.size(), test_deadline));
    }

    reader_task.Get();
    server_task.Get();
}

UTEST_MT(TlsWrapper, RecvTimeoutsDoNotAffectConcurrentSend, 4) {
    static constexpr std::size_t kChunkSize = 1024 * 1024;
    static constexpr int kChunks = 8;
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing(
        [test_deadline](auto&& server) {
            crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
                crypto::LoadCertificatesChainFromString(cert),
                crypto::PrivateKey::LoadFromString(key)
            );
            auto tls_server =
                io::TlsWrapper::StartTlsServer(std::forward<decltype(server)>(server), ssl_ctx, test_deadline);
            // Let the client's socket buffer fill up, so its writer has to wait in send().
            engine::SleepFor(10 * kShortTimeout);
            std::string chunk(kChunkSize, '\0');
            for (int i = 0; i < kChunks; ++i) {
                ASSERT_EQ(kChunkSize, tls_server.RecvAll(chunk.data(), chunk.size(), test_deadline));
            }
            ASSERT_EQ(1, tls_server.SendAll("x", 1, test_deadline));
        },
        std::move(server)
    );

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);

    // Polls with short deadlines, like a websocket read loop does.
    auto reader_task = engine::AsyncNoTracing([&tls_client, test_deadline] {
        while (!test_deadline.IsReached()) {
            char c = 0;
            try {
                ASSERT_EQ(1, tls_client.RecvSome(&c, 1, Deadline::FromDuration(kShortTimeout)));
                EXPECT_EQ('x', c);
                return;
            } catch (const io::IoTimeout&) {
                ASSERT_TRUE(tls_client.IsValid());
            }
        }
        FAIL() << "Reply was not received";
    });

    // The send buffer fills up, so the writer waits in send() with its own deadline.
    const std::string chunk(kChunkSize, 'a');
    for (int i = 0; i < kChunks; ++i) {
        ASSERT_EQ(kChunkSize, tls_client.SendAll(chunk.data(), chunk.size(), test_deadline));
    }

    reader_task.Get();
    server_task.Get();
}

UTEST(TlsWrapper, DestructorDoesNotWaitForPeerRead) {
    constexpr int kBufferSize = 4096;
    const auto deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    TcpListener listener;
    auto [server, client] = listener.MakeSocketPair(deadline);
    client.SetOption(SOL_SOCKET, SO_SNDBUF, kBufferSize);
    server.SetOption(SOL_SOCKET, SO_RCVBUF, kBufferSize);

    engine::SingleConsumerEvent server_up;
    engine::SingleConsumerEvent release_server;
    auto server_task = engine::AsyncNoTracing([&server_up, &release_server, deadline](auto&& accepted) {
        crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
            crypto::LoadCertificatesChainFromString(cert),
            crypto::PrivateKey::LoadFromString(key)
        );
        auto tls_server = io::TlsWrapper::StartTlsServer(std::forward<decltype(accepted)>(accepted), ssl_ctx, deadline);
        server_up.Send();
        // Do not read. Closing the socket with unread data resets the connection.
        ASSERT_TRUE(release_server.WaitForEventUntil(deadline));
    }, std::move(server));

    std::optional<io::TlsWrapper> tls_client{io::TlsWrapper::StartTlsClient(std::move(client), {}, deadline)};
    ASSERT_TRUE(server_up.WaitForEventUntil(deadline));

    // Fill the kernel buffers past the wrapper, so it stays valid and close_notify does not fit.
    const std::string junk(kBufferSize, 'x');
    for (std::size_t len = junk.size(); len > 0; len /= 2) {
        while (::send(tls_client->GetRawFd(), junk.data(), len, MSG_DONTWAIT) > 0) {
        }
    }
    ASSERT_TRUE(tls_client->IsValid());

    auto destroy = engine::AsyncNoTracing([&tls_client] { tls_client.reset(); });
    const bool destroyed = engine::WaitAnyFor(std::chrono::seconds{2}, destroy).has_value();
    release_server.Send();
    server_task.Get();
    destroy.Get();
    EXPECT_TRUE(destroyed) << "TlsWrapper destructor blocked while the peer was not reading";
}

UTEST_MT(TlsWrapper, BothPeersRecvAndSendConcurrently, 4) {
    static constexpr std::size_t kMessageSize = 64 * 1024;
    static constexpr int kMessages = 8;
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    auto server_task = engine::AsyncNoTracing([test_deadline](auto&& accepted) {
        crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
            crypto::LoadCertificatesChainFromString(cert),
            crypto::PrivateKey::LoadFromString(key)
        );
        auto tls_server = io::TlsWrapper::StartTlsServer(
            std::forward<decltype(accepted)>(accepted), ssl_ctx, test_deadline
        );

        auto reader = engine::AsyncNoTracing([&tls_server, test_deadline] {
            std::string message(kMessageSize, '\0');
            for (int i = 0; i < kMessages; ++i) {
                ASSERT_EQ(kMessageSize, tls_server.RecvAll(message.data(), message.size(), test_deadline));
                EXPECT_EQ(std::string::npos, message.find_first_not_of(static_cast<char>('a' + i)));
            }
        });
        for (int i = 0; i < kMessages; ++i) {
            const std::string message(kMessageSize, static_cast<char>('A' + i));
            ASSERT_EQ(kMessageSize, tls_server.SendAll(message.data(), message.size(), test_deadline));
        }
        reader.Get();
    }, std::move(server));

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);
    auto reader = engine::AsyncNoTracing([&tls_client, test_deadline] {
        std::string message(kMessageSize, '\0');
        for (int i = 0; i < kMessages; ++i) {
            ASSERT_EQ(kMessageSize, tls_client.RecvAll(message.data(), message.size(), test_deadline));
            EXPECT_EQ(std::string::npos, message.find_first_not_of(static_cast<char>('A' + i)));
        }
    });
    for (int i = 0; i < kMessages; ++i) {
        const std::string message(kMessageSize, static_cast<char>('a' + i));
        ASSERT_EQ(kMessageSize, tls_client.SendAll(message.data(), message.size(), test_deadline));
    }
    reader.Get();
    server_task.Get();
}

UTEST_MT(TlsWrapper, WaitAnyWithConcurrentSend, 4) {
    const auto test_deadline = Deadline::FromDuration(utest::kMaxTestWaitTime);
    const std::string payload = "wait-any-payload";

    TcpListener tcp_listener;
    auto [server, client] = tcp_listener.MakeSocketPair(test_deadline);

    engine::SingleConsumerEvent reader_parked;
    engine::SingleConsumerEvent send_payload;
    auto server_task = engine::AsyncNoTracing([&send_payload, &payload, test_deadline](auto&& accepted) {
        crypto::SslCtx ssl_ctx = crypto::SslCtx::CreateServerTlsContext(
            crypto::LoadCertificatesChainFromString(cert),
            crypto::PrivateKey::LoadFromString(key)
        );
        auto tls_server = io::TlsWrapper::StartTlsServer(
            std::forward<decltype(accepted)>(accepted), ssl_ctx, test_deadline
        );
        ASSERT_TRUE(send_payload.WaitForEventUntil(test_deadline));
        ASSERT_EQ(payload.size(), tls_server.SendAll(payload.data(), payload.size(), test_deadline));
        char ping = 0;
        ASSERT_EQ(1, tls_server.RecvSome(&ping, 1, test_deadline));
        EXPECT_EQ('p', ping);
    }, std::move(server));

    auto tls_client = io::TlsWrapper::StartTlsClient(std::move(client), {}, test_deadline);
    auto& readable = tls_client.GetReadableBase();
    auto reader = engine::AsyncNoTracing([&readable, &reader_parked, test_deadline] {
        reader_parked.Send();
        ASSERT_TRUE(engine::WaitAnyUntil(test_deadline, readable).has_value());
    });
    ASSERT_TRUE(reader_parked.WaitForEventUntil(test_deadline));
    engine::SleepFor(std::chrono::milliseconds{50});

    // The writer runs beside the parked WaitAny and must not take its wakeup.
    auto writer = engine::AsyncNoTracing([&tls_client, test_deadline] {
        ASSERT_EQ(1, tls_client.SendAll("p", 1, test_deadline));
    });
    send_payload.Send();

    reader.Get();
    writer.Get();

    std::string received(payload.size(), '\0');
    ASSERT_EQ(payload.size(), tls_client.RecvAll(received.data(), received.size(), test_deadline));
    EXPECT_EQ(payload, received);
    server_task.Get();
}

USERVER_NAMESPACE_END
