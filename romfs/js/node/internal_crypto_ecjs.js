// The elliptic curves OpenSSL names and Mbed TLS has not, for the crypto
// binding: the binary ones (sect*, c2pnb*, c2tnb*, the WAP and Oakley ones)
// and the smaller or rarer prime ones (secp112r1, prime239v1, the brainpool
// twists, SM2, ...), on BigInt: their points, ECDH, ECDSA, and keys on them
// as SEC1, PKCS#8 and SPKI with the same methods as Mbed TLS's keys
// (src/core/nxsh_crypto.cpp). The curves' numbers are the standards' (SEC 2,
// X9.62, RFC 5639, WAP WTLS, RFC 2409, GM/T 0003). P-224's and secp224k1's
// are here too, for their compressed points, which Mbed TLS cannot read.
'use strict';

const nx = internal.nx;
const { Buffer } = require('buffer');
const der = require('internal/crypto_der');

// name oid field a b G n h: the field is p<hex> (GF(p)) or m<m>,<k>...
// (GF(2^m) with x^m + x^k... + 1), G is x and y; "=name" is the same curve
// as another; "-" for no OID; a name with # is no curve of its own.
const DATA = `
#secp224r1 1.3.132.0.33 pffffffffffffffffffffffffffffffff000000000000000000000001 fffffffffffffffffffffffffffffffefffffffffffffffffffffffe b4050a850c04b3abf54132565044b0b7d7bfd8ba270b39432355ffb4 b70e0cbd6bb4bf7f321390b94a03c1d356c21122343280d6115c1d21bd376388b5f723fb4c22dfe6cd4375a05a07476444d5819985007e34 ffffffffffffffffffffffffffff16a2e0b8f03e13dd29455c5c2a3d 1
#secp224k1 1.3.132.0.32 pfffffffffffffffffffffffffffffffffffffffffffffffeffffe56d 0 5 a1455b334df099df30fc28a169a467e9e47075a90f7e650eb6b7a45c7e089fed7fba344282cafbd6f7e319f7c0b0bd59e2ca4bdb556d61a5 10000000000000000000000000001dce8d2ec6184caf0a971769fb1f7 1
Oakley-EC2N-3 - m155,62 0 7338f 000000000000000000000000000000000000007b00000000000000000000000000000000000001c8 2aaaaaaaaaaaaaaaaaac7f3c7881bd0868fa86c 3
Oakley-EC2N-4 - m185,69 0 1ee9 00000000000000000000000000000000000000000000001800000000000000000000000000000000000000000000000d ffffffffffffffffffffffedf97c44db9f2420bafca75e 2
SM2 1.2.156.10197.1.301 pfffffffeffffffffffffffffffffffffffffffff00000000ffffffffffffffff fffffffeffffffffffffffffffffffffffffffff00000000fffffffffffffffc 28e9fa9e9d9f5e344d5a9e4bcf6509a7f39789f515ab8f92ddbcbd414d940e93 32c4ae2c1f1981195f9904466a39c9948fe30bbff2660be1715a4589334c74c7bc3736a2f4f6779c59bdcee36b692153d0a9877cc62a474002df32e52139f0a0 fffffffeffffffffffffffffffffffff7203df6b21c6052b53bbf40939d54123 1
brainpoolP160r1 1.3.36.3.3.2.8.1.1.1 pe95e4a5f737059dc60dfc7ad95b3d8139515620f 340e7be2a280eb74e2be61bada745d97e8f7c300 1e589a8595423412134faa2dbdec95c8d8675e58 bed5af16ea3f6a4f62938c4631eb5af7bdbcdbc31667cb477a1a8ec338f94741669c976316da6321 e95e4a5f737059dc60df5991d45029409e60fc09 1
brainpoolP160t1 1.3.36.3.3.2.8.1.1.2 pe95e4a5f737059dc60dfc7ad95b3d8139515620f e95e4a5f737059dc60dfc7ad95b3d8139515620c 7a556b6dae535b7b51ed2c4d7daa7a0b5c55f380 b199b13b9b34efc1397e64baeb05acc265ff2378add6718b7c7c1961f0991b842443772152c9e0ad e95e4a5f737059dc60df5991d45029409e60fc09 1
brainpoolP192r1 1.3.36.3.3.2.8.1.1.3 pc302f41d932a36cda7a3463093d18db78fce476de1a86297 6a91174076b1e0e19c39c031fe8685c1cae040e5c69a28ef 469a28ef7c28cca3dc721d044f4496bcca7ef4146fbf25c9 c0a0647eaab6a48753b033c56cb0f0900a2f5c4853375fd614b690866abd5bb88b5f4828c1490002e6773fa2fa299b8f c302f41d932a36cda7a3462f9e9e916b5be8f1029ac4acc1 1
brainpoolP192t1 1.3.36.3.3.2.8.1.1.4 pc302f41d932a36cda7a3463093d18db78fce476de1a86297 c302f41d932a36cda7a3463093d18db78fce476de1a86294 13d56ffaec78681e68f9deb43b35bec2fb68542e27897b79 3ae9e58c82f63c30282e1fe7bbf43fa72c446af6f4618129097e2c5667c2223a902ab5ca449d0084b7e5b3de7ccc01c9 c302f41d932a36cda7a3462f9e9e916b5be8f1029ac4acc1 1
brainpoolP224r1 1.3.36.3.3.2.8.1.1.5 pd7c134aa264366862a18302575d1d787b09f075797da89f57ec8c0ff 68a5e62ca9ce6c1c299803a6c1530b514e182ad8b0042a59cad29f43 2580f63ccfe44138870713b1a92369e33e2135d266dbb372386c400b 0d9029ad2c7e5cf4340823b2a87dc68c9e4ce3174c1e6efdee12c07d58aa56f772c0726f24c6b89e4ecdac24354b9e99caa3f6d3761402cd d7c134aa264366862a18302575d0fb98d116bc4b6ddebca3a5a7939f 1
brainpoolP224t1 1.3.36.3.3.2.8.1.1.6 pd7c134aa264366862a18302575d1d787b09f075797da89f57ec8c0ff d7c134aa264366862a18302575d1d787b09f075797da89f57ec8c0fc 4b337d934104cd7bef271bf60ced1ed20da14c08b3bb64f18a60888d 6ab1e344ce25ff3896424e7ffe14762ecb49f8928ac0c76029b4d5800374e9f5143e568cd23f3f4d7c0d4b1e41c8cc0d1c6abd5f1a46db4c d7c134aa264366862a18302575d0fb98d116bc4b6ddebca3a5a7939f 1
brainpoolP256t1 1.3.36.3.3.2.8.1.1.8 pa9fb57dba1eea9bc3e660a909d838d726e3bf623d52620282013481d1f6e5377 a9fb57dba1eea9bc3e660a909d838d726e3bf623d52620282013481d1f6e5374 662c61c430d84ea4fe66a7733d0b76b7bf93ebc4af2f49256ae58101fee92b04 a3e8eb3cc1cfe7b7732213b23a656149afa142c47aafbc2b79a191562e1305f42d996c823439c56d7f7b22e14644417e69bcb6de39d027001dabe8f35b25c9be a9fb57dba1eea9bc3e660a909d838d718c397aa3b561a6f7901e0e82974856a7 1
brainpoolP320r1 1.3.36.3.3.2.8.1.1.9 pd35e472036bc4fb7e13c785ed201e065f98fcfa6f6f40def4f92b9ec7893ec28fcd412b1f1b32e27 3ee30b568fbab0f883ccebd46d3f3bb8a2a73513f5eb79da66190eb085ffa9f492f375a97d860eb4 520883949dfdbc42d3ad198640688a6fe13f41349554b49acc31dccd884539816f5eb4ac8fb1f1a6 43bd7e9afb53d8b85289bcc48ee5bfe6f20137d10a087eb6e7871e2a10a599c710af8d0d39e2061114fdd05545ec1cc8ab4093247f77275e0743ffed117182eaa9c77877aaac6ac7d35245d1692e8ee1 d35e472036bc4fb7e13c785ed201e065f98fcfa5b68f12a32d482ec7ee8658e98691555b44c59311 1
brainpoolP320t1 1.3.36.3.3.2.8.1.1.10 pd35e472036bc4fb7e13c785ed201e065f98fcfa6f6f40def4f92b9ec7893ec28fcd412b1f1b32e27 d35e472036bc4fb7e13c785ed201e065f98fcfa6f6f40def4f92b9ec7893ec28fcd412b1f1b32e24 a7f561e038eb1ed560b3d147db782013064c19f27ed27c6780aaf77fb8a547ceb5b4fef422340353 925be9fb01afc6fb4d3e7d4990010f813408ab106c4f09cb7ee07868cc136fff3357f624a21bed5263ba3a7a27483ebf6671dbef7abb30ebee084e58a0b077ad42a5a0989d1ee71b1b9bc0455fb0d2c3 d35e472036bc4fb7e13c785ed201e065f98fcfa5b68f12a32d482ec7ee8658e98691555b44c59311 1
brainpoolP384t1 1.3.36.3.3.2.8.1.1.12 p8cb91e82a3386d280f5d6f7e50e641df152f7109ed5456b412b1da197fb71123acd3a729901d1a71874700133107ec53 8cb91e82a3386d280f5d6f7e50e641df152f7109ed5456b412b1da197fb71123acd3a729901d1a71874700133107ec50 7f519eada7bda81bd826dba647910f8c4b9346ed8ccdc64e4b1abd11756dce1d2074aa263b88805ced70355a33b471ee 18de98b02db9a306f2afcd7235f72a819b80ab12ebd653172476fecd462aabffc4ff191b946a5f54d8d0aa2f418808cc25ab056962d30651a114afd2755ad336747f93475b7a1fca3b88f2b6a208ccfe469408584dc2b2912675bf5b9e582928 8cb91e82a3386d280f5d6f7e50e641df152f7109ed5456b31f166e6cac0425a7cf3ab6af6b7fc3103b883202e9046565 1
brainpoolP512t1 1.3.36.3.3.2.8.1.1.14 paadd9db8dbe9c48b3fd4e6ae33c9fc07cb308db3b3c9d20ed6639cca703308717d4d9b009bc66842aecda12ae6a380e62881ff2f2d82c68528aa6056583a48f3 aadd9db8dbe9c48b3fd4e6ae33c9fc07cb308db3b3c9d20ed6639cca703308717d4d9b009bc66842aecda12ae6a380e62881ff2f2d82c68528aa6056583a48f0 7cbbbcf9441cfab76e1890e46884eae321f70c0bcb4981527897504bec3e36a62bcdfa2304976540f6450085f2dae145c22553b465763689180ea2571867423e 640ece5c12788717b9c1ba06cbc2a6feba85842458c56dde9db1758d39c0313d82ba51735cdb3ea499aa77a7d6943a64f7a3f25fe26f06b51baa2696fa9035da5b534bd595f5af0fa2c892376c84ace1bb4e3019b71634c01131159cae03cee9d9932184beef216bd71df2dadf86a627306ecff96dbb8bace198b61e00f8b332 aadd9db8dbe9c48b3fd4e6ae33c9fc07cb308db3b3c9d20ed6639cca70330870553e5c414ca92619418661197fac10471db1d381085ddaddb58796829ca90069 1
c2pnb163v1 1.2.840.10045.3.0.1 m163,1,2,8 72546b5435234a422e0789675f432c89435de5242 c9517d06d5240d3cff38c74b20b6cd4d6f9dd4d9 07af69989546103d79329fcc3d74880f33bbe803cb01ec23211b5966adea1d3f87f7ea5848aef0b7ca9f 400000000000000000001e60fc8821cc74daeafc1 2
c2pnb163v2 1.2.840.10045.3.0.2 m163,1,2,8 108b39e77c4b108bed981ed0e890e117c511cf072 667aceb38af4e488c407433ffae4f1c811638df20 0024266e4eb5106d0a964d92c4860e2671db9b6cc5079f684ddf6684c5cd258b3890021b2386dfd19fc5 3fffffffffffffffffffdf64de1151adbb78f10a7 2
c2pnb163v3 1.2.840.10045.3.0.3 m163,1,2,8 7a526c63d3e25a256a007699f5447e32ae456b50e 3f7061798eb99e238fd6f1bf95b48feeb4854252b 02f9f87b7c574d0bdecf8a22e6524775f98cdebdcb05b935590c155e17ea48eb3ff3718b893df59a05d0 3fffffffffffffffffffe1aee140f110aff961309 2
c2pnb176v1 1.2.840.10045.3.0.4 m176,1,2,43 e4e6db2995065c407d9d39b8d0967b96704ba8e9c90b 5dda470abe6414de8ec133ae28e9bbd7fcec0ae0fff2 8d16c2866798b600f9f08bb4a8e860f3298ce04a57986fa4539c2dadddd6bab5167d61b436e1d92bb16a562c 10092537397eca4f6145799d62b0a19ce06fe26ad ff6e
c2pnb208w1 1.2.840.10045.3.0.10 m208,1,2,83 0 c8619ed45a62e6212e1160349e2bfa844439fafc2a3fd1638f9e 89fdfbe4abe193df9559ecf07ac0ce78554e2784eb8c1ed1a57a0f55b51a06e78e9ac38a035ff520d8b01781beb1a6bb08617de3 101baf95c9723c57b6c21da2eff2d5ed588bdd5717e212f9d fe48
c2pnb272w1 1.2.840.10045.3.0.16 m272,1,3,56 91a091f03b5fba4ab2ccf49c4edd220fb028712d42be752b2c40094dbacdb586fb20 7167efc92bb2e3ce7c8aaaff34e12a9c557003d7c73a6faf003f99f6cc8482e540f7 6108babb2ceebcf787058a056cbe0cfe622d7723a289e08a07ae13ef0d10d171dd8d10c7695716851eef6ba7f6872e6142fbd241b830ff5efcaceccab05e02005dde9d23 100faf51354e0e39e4892df6e319c72c8161603fa45aa7b998a167b8f1e629521 ff06
c2pnb304w1 1.2.840.10045.3.0.17 m304,1,2,11 fd0d693149a118f651e6dce6802085377e5f882d1b510b44160074c1288078365a0396c8e681 bddb97e555a50a908e43b01c798ea5daa6788f1ea2794efcf57166b8c14039601e55827340be 197b07845e9be2d96adb0f5f3c7f2cffbd7a3eb8b6fec35c7fd67f26ddf6285a644f740a2614e19fbeb76e0da171517ecf401b50289bf014103288527a9b416a105e80260b549fdc1b92c03b 101d556572aabac800101d556572aabac8001022d5c91dd173f8fb561da6899164443051d fe2e
c2pnb368w1 1.2.840.10045.3.0.19 m368,1,2,85 e0d2ee25095206f5e2a4f9ed229f1f256e79a0e2b455970d8d0d865bd94778c576d62f0ab7519ccd2a1a906ae30d fc1217d4320a90452c760a58edcd30c8dd069b3c34453837a34ed50cb54917e1c2112d84d164f444f8f74786046a 1085e2755381dccce3c1557afa10c2f0c0c2825646c5b34a394cbcfa8bc16b22e7e789e927be216f02e1fb136a5f7b3eb1bddcba62d5d8b2059b525797fc73822c59059c623a45ff3843cee8f87cd1855adaa81e2a0750b80fda2310 10090512da9af72b08349d98a5dd4c7b0532eca51ce03e2d10f3b7ac579bd87e909ae40a6f131e9cfce5bd967 ff70
c2tnb191v1 1.2.840.10045.3.0.5 m191,9 2866537b676752636a68f56554e12640276b649ef7526267 2e45ef571f00786f67b0081b9495a3d95462f5de0aa185ec 36b3daf8a23206f9c4f299d7b21a9c369137f2c84ae1aa0d765be73433b3f95e332932e70ea245ca2418ea0ef98018fb 40000000000000000000000004a20e90c39067c893bbb9a5 2
c2tnb191v2 1.2.840.10045.3.0.6 m191,9 401028774d7777c7b7666d1366ea432071274f89ff01e718 620048d28bcbd03b6249c99182b7c8cd19700c362c46a01 3809b2b7cc1b28cc5a87926aad83fd28789e81e2c9e3bf1017434386626d14f3dbf01760d9213a3e1cf37aec437d668a 20000000000000000000000050508cb89f652824e06b8173 4
c2tnb191v3 1.2.840.10045.3.0.7 m191,9 6c01074756099122221056911c77d77e77a777e7e7e77fcb 71fe1af926cf847989efef8db459f66394d90f32ad3f15e8 375d4ce24fde434489de8746e71786015009e66e38a926dd545a39176196575d985999366e6ad34ce0a77cd7127b06be 155555555555555555555555610c0b196812bfb6288a3ea3 6
c2tnb239v1 1.2.840.10045.3.0.11 m239,36 32010857077c5431123a46b808906756f543423e8d27877578125778ac76 790408f2eedaf392b012edefb3392f30f4327c0ca3f31fc383c422aa8c16 57927098fa932e7c0a96d3fd5b706ef7e5f5c156e16b7e7c86038552e91d61d8ee5077c33fecf6f1a16b268de469c3c7744ea9a971649fc7a9616305 2000000000000000000000000000000f4d42ffe1492a4993f1cad666e447 4
c2tnb239v2 1.2.840.10045.3.0.12 m239,36 4230017757a767fae42398569b746325d45313af0766266479b75654e65f 5037ea654196cff0cd82b2c14a2fcf2e3ff8775285b545722f03eacdb74b 28f9d04e900069c8dc47a08534fe76d2b900b7d7ef31f5709f200c4ca2055667334c45aff3b5a03bad9dd75e2c71a99362567d5453f7fa6e227ec833 1555555555555555555555555555553c6f2885259c31e3fcdf154624522d 6
c2tnb239v3 1.2.840.10045.3.0.13 m239,36 1238774666a67766d6676f778e676b66999176666e687666d8766c66a9f 6a941977ba9f6a435199acfc51067ed587f519c5ecb541b8e44111de1d40 70f6e9d04d289c4e89913ce3530bfde903977d42b146d539bf1bde4e9c922e5a0eaf6e5e1305b9004dce5c0ed7fe59a35608f33837c816d80b79f461 cccccccccccccccccccccccccccccac4912d2d9df903ef9888b8a0e4cff a
c2tnb359v1 1.2.840.10045.3.0.18 m359,68 5667676a654b20754f356ea92017d946567c46675556f19556a04616b567d223a5e05656fb549016a96656a557 2472e2d0197c49363f1fe7f5b6db075d52b6947d135d8ca445805d39bc345626089687742b6329e70680231988 3c258ef3047767e7ede0f1fdaa79daee3841366a132e163aced4ed2401df9c6bdcde98e8e707c07a2239b1b09753d7e08529547048121e9c95f3791dd804963948f34fae7bf44ea82365dc7868fe57e4ae2de211305a407104bd 1af286bca1af286bca1af286bca1af286bca1af286bc9fb8f6b85c556892c20a7eb964fe7719e74f490758d3b 4c
c2tnb431r1 1.2.840.10045.3.0.20 m431,120 1a827ef00dd6fc0e234caf046c6a5d8a85395b236cc4ad2cf32a0cadbdc9ddf620b0eb9906d0957f6c6feacd615468df104de296cd8f 10d9b4a3d9047d8b154359abfb1b7f5485b04ceb868237ddc9deda982a679a5a919b626d4e50a8dd731b107a9962381fb5d807bf2618 120fc05d3c67a99de161d2f4092622feca701be4f50f4758714e8a87bbf2a658ef8c21e7c5efe965361f6c2999c0c247b0dbd70ce6b720d0af8903a96f8d5fa2c255745d3c451b302c9346d9b7e485e7bce41f6b591f3e8f6addcbb0bc4c2f947a7de1a89b625d6a598b3760 340340340340340340340340340340340340340340340340340340323c313fab50589703b5ec68d3587fec60d161cc149c1ad4a91 2760
prime192v2 1.2.840.10045.3.1.2 pfffffffffffffffffffffffffffffffeffffffffffffffff fffffffffffffffffffffffffffffffefffffffffffffffc cc22d6dfb95c6b25e49c0d6364a4e5980c393aa21668d953 eea2bae7e1497842f2de7769cfe9c989c072ad696f48034a6574d11d69b6ec7a672bb82a083df2f2b0847de970b2de15 fffffffffffffffffffffffe5fb1a724dc80418648d8dd31 1
prime192v3 1.2.840.10045.3.1.3 pfffffffffffffffffffffffffffffffeffffffffffffffff fffffffffffffffffffffffffffffffefffffffffffffffc 22123dc2395a05caa7423daeccc94760a7d462256bd56916 7d29778100c65a1da1783716588dce2b8b4aee8e228f189638a90f22637337334b49dcb66a6dc8f9978aca7648a943b0 ffffffffffffffffffffffff7a62d031c83f4294f640ec13 1
prime239v1 1.2.840.10045.3.1.4 p7fffffffffffffffffffffff7fffffffffff8000000000007fffffffffff 7fffffffffffffffffffffff7fffffffffff8000000000007ffffffffffc 6b016c3bdcf18941d0d654921475ca71a9db2fb27d1d37796185c2942c0a 0ffa963cdca8816ccc33b8642bedf905c3d358573d3f27fbbd3b3cb9aaaf7debe8e4e90a5dae6e4054ca530ba04654b36818ce226b39fccb7b02f1ae 7fffffffffffffffffffffff7fffff9e5e9a9f5d9071fbd1522688909d0b 1
prime239v2 1.2.840.10045.3.1.5 p7fffffffffffffffffffffff7fffffffffff8000000000007fffffffffff 7fffffffffffffffffffffff7fffffffffff8000000000007ffffffffffc 617fab6832576cbbfed50d99f0249c3fee58b94ba0038c7ae84c8c832f2c 38af09d98727705120c921bb5e9e26296a3cdcf2f35757a0eafd87b830e75b0125e4dbea0ec7206da0fc01d9b081329fb555de6ef460237dff8be4ba 7fffffffffffffffffffffff800000cfa7e8594377d414c03821bc582063 1
prime239v3 1.2.840.10045.3.1.6 p7fffffffffffffffffffffff7fffffffffff8000000000007fffffffffff 7fffffffffffffffffffffff7fffffffffff8000000000007ffffffffffc 255705fa2a306654b1f4cb03d6a750a30c250102d4988717d9ba15ab6d3e 6768ae8e18bb92cfcf005c949aa2c6d94853d0e660bbf854b1c9505fe95a1607e6898f390c06bc1d552bad226f3b6fcfe48b6e818499af18e3ed6cf3 7fffffffffffffffffffffff7fffff975deb41b3a6057c3c432146526551 1
secp112r1 1.3.132.0.6 pdb7c2abf62e35e668076bead208b db7c2abf62e35e668076bead2088 659ef8ba043916eede8911702b22 09487239995a5ee76b55f9c2f098a89ce5af8724c0a23e0e0ff77500 db7c2abf62e35e7628dfac6561c5 1
secp112r2 1.3.132.0.7 pdb7c2abf62e35e668076bead208b 6127c24c05f38a0aaaf65c0ef02c 51def1815db5ed74fcc34c85d709 4ba30ab5e892b4e1649dd0928643adcd46f5882e3747def36e956e97 36df0aafd8b8d7597ca10520d04b 4
secp128r1 1.3.132.0.28 pfffffffdffffffffffffffffffffffff fffffffdfffffffffffffffffffffffc e87579c11079f43dd824993c2cee5ed3 161ff7528b899b2d0c28607ca52c5b86cf5ac8395bafeb13c02da292dded7a83 fffffffe0000000075a30d1b9038a115 1
secp128r2 1.3.132.0.29 pfffffffdffffffffffffffffffffffff d6031998d1b3bbfebf59cc9bbff9aee1 5eeefca380d02919dc2c6558bb6d8a5d 7b6aa5d85e572983e6fb32a7cdebc14027b6916a894d3aee7106fe805fc34b44 3fffffff7fffffffbe0024720613b5a3 4
secp160k1 1.3.132.0.9 pfffffffffffffffffffffffffffffffeffffac73 0 7 3b4c382ce37aa192a4019e763036f4f5dd4d7ebb938cf935318fdced6bc28286531733c3f03c4fee 100000000000000000001b8fa16dfab9aca16b6b3 1
secp160r1 1.3.132.0.8 pffffffffffffffffffffffffffffffff7fffffff ffffffffffffffffffffffffffffffff7ffffffc 1c97befc54bd7a8b65acf89f81d4d4adc565fa45 4a96b5688ef573284664698968c38bb913cbfc8223a628553168947d59dcc912042351377ac5fb32 100000000000000000001f4c8f927aed3ca752257 1
secp160r2 1.3.132.0.30 pfffffffffffffffffffffffffffffffeffffac73 fffffffffffffffffffffffffffffffeffffac70 b4e134d3fb59eb8bab57274904664d5af50388ba 52dcb034293a117e1f4ff11b30f7199d3144ce6dfeaffef2e331f296e071fa0df9982cfea7d43f2e 100000000000000000000351ee786a818f3a1a16b 1
sect113r1 1.3.132.0.4 m113,9 3088250ca6e7c7fe649ce85820f7 e8bee4d3e2260744188be0e9c723 009d73616f35f4ab1407d73562c10f00a52830277958ee84d1315ed31886 100000000000000d9ccec8a39e56f 2
sect113r2 1.3.132.0.5 m113,9 689918dbec7e5a0dd6dfc0aa55c7 95e9a9ec9b297bd4bf36e059184f 01a57a6a7b26ca5ef52fcdb816479700b3adc94ed1fe674c06e695baba1d 10000000000000108789b2496af93 2
sect131r1 1.3.132.0.22 m131,2,3,8 7a11b09a76b562144418ff3ff8c2570b8 217c05610884b63b9c6c7291678f9d341 0081baf91fdf9833c40f9c181343638399078c6e7ea38c001f73c8134b1b4ef9e150 400000000000000023123953a9464b54d 2
sect131r2 1.3.132.0.23 m131,2,3,8 3e5a88919d7cafcbf415f07c2176573b2 4b8266a46c55657ac734ce38f018f2192 0356dcd8f2f95031ad652d23951bb366a80648f06d867940a5366d9e265de9eb240f 400000000000000016954a233049ba98f 2
sect163k1 1.3.132.0.1 m163,3,6,7 1 1 02fe13c0537bbc11acaa07d793de4e6d5e5c94eee80289070fb05d38ff58321f2e800536d538ccdaa3d9 4000000000000000000020108a2e0cc0d99f8a5ef 2
sect163r1 1.3.132.0.2 m163,3,6,7 7b6882caaefa84f9554ff8428bd88e246d2782ae2 713612dcddcb40aab946bda29ca91f73af958afd9 0369979697ab43897789566789567f787a7876a65400435edb42efafb2989d51fefce3c80988f41ff883 3ffffffffffffffffffff48aab689c29ca710279b 2
sect163r2 1.3.132.0.15 m163,3,6,7 1 20a601907b8c953ca1481eb10512f78744a3205fd 03f0eba16286a2d57ea0991168d4994637e8343e3600d51fbc6c71a0094fa2cdd545b11c5c0c797324f1 40000000000000000000292fe77e70c12a4234c33 2
sect193r1 1.3.132.0.24 m193,15 17858feb7a98975169e171f77b4087de098ac8a911df7b01 fdfb49bfe6c3a89facadaa7a1e5bbc7cc1c2e5d831478814 01f481bc5f0ff84a74ad6cdf6fdef4bf6179625372d8c0c5e10025e399f2903712ccf3ea9e3a1ad17fb0b3201b6af7ce1b05 1000000000000000000000000c7f34a778f443acc920eba49 2
sect193r2 1.3.132.0.25 m193,15 163f35a5137c2ce3ea6ed8667190b0bc43ecd69977702709b c9bb9e8927d4d64c377e2ab2856a5b16e3efb7f61d4316ae 00d9b67d192e0367c803f39e1a7e82ca14a651350aae617e8f01ce94335607c304ac29e7defbd9ca01f596f927224cdecf6c 10000000000000000000000015aab561b005413ccd4ee99d5 2
sect233k1 1.3.132.0.26 m233,74 0 1 017232ba853a7e731af129f22ff4149563a419c26bf50a4c9d6eefad612601db537dece819b7f70f555a67c427a8cd9bf18aeb9b56e0c11056fae6a3 8000000000000000000000000000069d5bb915bcd46efb1ad5f173abdf 4
sect233r1 1.3.132.0.27 m233,74 1 66647ede6c332c7f8c0923bb58213b333b20e9ce4281fe115f7d8f90ad 00fac9dfcbac8313bb2139f1bb755fef65bc391f8b36f8f8eb7371fd558b01006a08a41903350678e58528bebf8a0beff867a7ca36716f7e01f81052 1000000000000000000000000000013e974e72f8a6922031d2603cfe0d7 2
sect239k1 1.3.132.0.3 m239,158 0 1 29a0b6a887a983e9730988a68727a8b2d126c44cc2cc7b2a6555193035dc76310804f12e549bdb011c103089e73510acb275fc312a5dc6b76553f0ca 2000000000000000000000000000005a79fec67cb6e91f1c1da800e478a5 4
sect283k1 1.3.132.0.16 m283,5,7,12 0 1 0503213f78ca44883f1a3b8162f188e553cd265f23c1567a16876913b0c2ac245849283601ccda380f1c9e318d90f95d07e5426fe87e45c0e8184698e45962364e34116177dd2259 1ffffffffffffffffffffffffffffffffffe9ae2ed07577265dff7f94451e061e163c61 4
sect283r1 1.3.132.0.17 m283,5,7,12 1 27b680ac8b8596da5a4af8a19a0303fca97fd7645309fa2a581485af6263e313b79a2f5 05f939258db7dd90e1934f8c70b0dfec2eed25b8557eac9c80e2e198f8cdbecd86b1205303676854fe24141cb98fe6d4b20d02b4516ff702350eddb0826779c813f0df45be8112f4 3ffffffffffffffffffffffffffffffffffef90399660fc938a90165b042a7cefadb307 2
sect409k1 1.3.132.0.36 m409,87 0 1 0060f05f658f49c1ad3ab1890f7184210efd0987e307c84c27accfb8f9f67cc2c460189eb5aaaa62ee222eb1b35540cfe902374601e369050b7c4e42acba1dacbf04299c3460782f918ea427e6325165e9ea10e3da5f6c42e9c55215aa9ca27a5863ec48d8e0286b 7ffffffffffffffffffffffffffffffffffffffffffffffffffe5f83b2d4ea20400ec4557d5ed3e3e7ca5b4b5c83b8e01e5fcf 4
sect409r1 1.3.132.0.37 m409,87 1 21a5c2c8ee9feb5c4b9a753b7b476b7fd6422ef1f3dd674761fa99d6ac27c8a9a197b272822f6cd57a55aa4f50ae317b13545f 015d4860d088ddb3496b0c6064756260441cde4af1771d4db01ffe5b34e59703dc255a868a1180515603aeab60794e54bb7996a70061b1cfab6be5f32bbfa78324ed106a7636b9c5a7bd198d0158aa4f5488d08f38514f1fdf4b4f40d2181b3681c364ba0273c706 10000000000000000000000000000000000000000000000000001e2aad6a612f33307be5fa47c3c9e052f838164cd37d9a21173 2
sect571k1 1.3.132.0.38 m571,2,5,10 0 1 026eb7a859923fbc82189631f8103fe4ac9ca2970012d5d46024804801841ca44370958493b205e647da304db4ceb08cbbd1ba39494776fb988b47174dca88c7e2945283a01c89720349dc807f4fbf374f4aeade3bca95314dd58cec9f307a54ffc61efc006d8a2c9d4979c0ac44aea74fbebbb9f772aedcb620b01a7ba7af1b320430c8591984f601cd4c143ef1c7a3 20000000000000000000000000000000000000000000000000000000000000000000000131850e1f19a63e4b391a8db917f4138b630d84be5d639381e91deb45cfe778f637c1001 4
sect571r1 1.3.132.0.39 m571,2,5,10 1 2f40e7e2221f295de297117b7f3d62f5c6a97ffcb8ceff1cd6ba8ce4a9a18ad84ffabbd8efa59332be7ad6756a66e294afd185a78ff12aa520e4de739baca0c7ffeff7f2955727a 0303001d34b856296c16c0d40d3cd7750a93d1d2955fa80aa5f40fc8db7b2abdbde53950f4c0d293cdd711a35b67fb1499ae60038614f1394abfa3b4c850d927e1e7769c8eec2d19037bf27342da639b6dccfffeb73d69d78c6c27a6009cbbca1980f8533921e8a684423e43bab08a576291af8f461bb2a8b3531d2f0485c19b16e2f1516e23dd3c1a4827af1b8ac15b 3ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffe661ce18ff55987308059b186823851ec7dd9ca1161de93d5174d66e8382e9bb2fe84e47 2
wap-wsg-idm-ecid-wtls1 2.23.43.1.4.1 m113,9 1 1 01667979a40ba497e5d5c27078061700f44b4af1ecc2630e08785cebcc15 fffffffffffffffdbf91af6dea73 2
wap-wsg-idm-ecid-wtls10 2.23.43.1.4.10 =sect233k1
wap-wsg-idm-ecid-wtls11 2.23.43.1.4.11 =sect233r1
wap-wsg-idm-ecid-wtls12 2.23.43.1.4.12 =secp224r1
wap-wsg-idm-ecid-wtls3 2.23.43.1.4.3 =sect163k1
wap-wsg-idm-ecid-wtls4 2.23.43.1.4.4 =sect113r1
wap-wsg-idm-ecid-wtls5 2.23.43.1.4.5 =c2pnb163v1
wap-wsg-idm-ecid-wtls6 2.23.43.1.4.6 =secp112r1
wap-wsg-idm-ecid-wtls7 2.23.43.1.4.7 =secp160r2
wap-wsg-idm-ecid-wtls8 2.23.43.1.4.8 pfffffffffffffffffffffffffde7 0 3 00000000000000000000000000010000000000000000000000000002 100000000000001ecea551ad837e9 1
wap-wsg-idm-ecid-wtls9 2.23.43.1.4.9 pfffffffffffffffffffffffffffffffffffc808f 0 3 00000000000000000000000000000000000000010000000000000000000000000000000000000002 100000000000000000001cdc98ae0e2de574abf33 1
`;

const ID_BASE = 100;
const nist = {
  sect163k1: 'K-163', sect163r2: 'B-163', sect233k1: 'K-233', sect233r1: 'B-233', sect283k1: 'K-283',
  sect283r1: 'B-283', sect409k1: 'K-409', sect409r1: 'B-409', sect571k1: 'K-571', sect571r1: 'B-571',
};

const big = (hex) => BigInt('0x' + hex);

function bitLen(x) {
  if (x === 0n) return 0;
  const s = x.toString(16);
  return s.length * 4 - (Math.clz32(parseInt(s[0], 16)) - 28);
}

// What the curve table needs of each, read now; the numbers when used.
const fields = new Map();   // name -> [field, a, b, G, n, h]
const curves = [];          // { name, oid, id, bits (the order's), fieldBytes, js }
for (const line of DATA.split('\n')) {
  if (!line) continue;
  const [name, oid, ...rest] = line.split(' ');
  const f = rest[0][0] === '=' ? fields.get(rest[0].slice(1)) : rest;
  const bare = name.replace('#', '');
  fields.set(bare, f);
  if (name[0] === '#') continue;
  const fieldBits = f[0][0] === 'p' ? bitLen(big(f[0].slice(1))) : Number(f[0].slice(1).split(',')[0]);
  curves.push({
    name, oid: oid === '-' ? undefined : oid, id: ID_BASE + curves.length, bits: bitLen(big(f[4])),
    fieldBytes: Math.ceil(fieldBits / 8), nist: nist[name], js: true,
  });
}
// Mbed TLS's group ids of the curves whose compressed points are read here.
const nativeNames = { 2: 'secp224r1', 11: 'secp224k1' };

function mod(a, m) {
  const r = a % m;
  return r < 0n ? r + m : r;
}

function modPow(b, e, m) {
  let r = 1n;
  b = mod(b, m);
  while (e > 0n) {
    if (e & 1n) r = (r * b) % m;
    b = (b * b) % m;
    e >>= 1n;
  }
  return r;
}

function modInv(a, m) {
  let [r0, r1] = [mod(a, m), m];
  let [s0, s1] = [1n, 0n];
  while (r1 !== 0n) {
    const q = r0 / r1;
    [r0, r1] = [r1, r0 - q * r1];
    [s0, s1] = [s1, s0 - q * s1];
  }
  return r0 === 1n ? mod(s0, m) : 0n;
}

function randomBelow(n) {
  const len = Math.ceil(bitLen(n) / 8) + 8;
  return mod(big(Buffer.from(nx.randomBytes(len)).toString('hex')), n);
}

// ── y^2 = x^3 + ax + b over GF(p), Jacobian coordinates ──

class PrimeCurve {
  constructor(f) {
    this.p = big(f[0].slice(1));
    this.a = big(f[1]);
    this.b = big(f[2]);
    this.fieldBytes = Math.ceil(bitLen(this.p) / 8);
    const g = f[3], half = g.length / 2;
    this.G = { x: big(g.slice(0, half)), y: big(g.slice(half)) };
    this.n = big(f[4]);
    this.h = big(f[5]);
  }

  m(a) { return mod(a, this.p); }

  inField(v) { return v >= 0n && v < this.p; }

  onCurve(P) {
    const { x, y } = P;
    return this.inField(x) && this.inField(y) && this.m(y * y - x * x * x - this.a * x - this.b) === 0n;
  }

  dbl(P) {
    const [X, Y, Z] = P;
    if (Z === 0n || Y === 0n) return [1n, 1n, 0n];
    const XX = this.m(X * X), YY = this.m(Y * Y), YYYY = this.m(YY * YY), ZZ = this.m(Z * Z);
    const S = this.m(4n * X * YY);
    const M = this.m(3n * XX + this.a * ZZ * ZZ);
    const X3 = this.m(M * M - 2n * S);
    return [X3, this.m(M * (S - X3) - 8n * YYYY), this.m(2n * Y * Z)];
  }

  // P (Jacobian) + q (affine).
  addMixed(P, q) {
    const [X1, Y1, Z1] = P;
    if (Z1 === 0n) return [q.x, q.y, 1n];
    const Z1Z1 = this.m(Z1 * Z1);
    const H = this.m(q.x * Z1Z1 - X1);
    const r = this.m(2n * (q.y * Z1 * Z1Z1 - Y1));
    if (H === 0n) return r === 0n ? this.dbl([q.x, q.y, 1n]) : [1n, 1n, 0n];
    const HH = this.m(H * H), I = 4n * HH, J = this.m(H * I), V = this.m(X1 * I);
    const X3 = this.m(r * r - J - 2n * V);
    return [X3, this.m(r * (V - X3) - 2n * Y1 * J), this.m(2n * Z1 * H)];
  }

  affine(P) {
    const [X, Y, Z] = P;
    if (Z === 0n) return null;
    const zi = modInv(Z, this.p), zi2 = this.m(zi * zi);
    return { x: this.m(X * zi2), y: this.m(Y * zi2 * zi) };
  }

  sqrt(v) {
    const p = this.p;
    v = this.m(v);
    if (v === 0n) return 0n;
    if (modPow(v, (p - 1n) / 2n, p) !== 1n) return null;
    if (p % 4n === 3n) return modPow(v, (p + 1n) / 4n, p);
    let q = p - 1n, s = 0;
    while (!(q & 1n)) {
      q >>= 1n;
      s++;
    }
    let z = 2n;
    while (modPow(z, (p - 1n) / 2n, p) !== p - 1n) z++;
    let c = modPow(z, q, p), t = modPow(v, q, p), r = modPow(v, (q + 1n) / 2n, p);
    while (t !== 1n) {
      let i = 0;
      for (let t2 = t; t2 !== 1n; t2 = (t2 * t2) % p) i++;
      const b = modPow(c, 1n << BigInt(s - i - 1), p);
      s = i;
      c = (b * b) % p;
      t = (t * c) % p;
      r = (r * b) % p;
    }
    return r;
  }

  decompress(x, bit) {
    if (!this.inField(x)) return null;
    let y = this.sqrt(x * x * x + this.a * x + this.b);
    if (y === null || (y === 0n && bit)) return null;
    if (Number(y & 1n) !== bit) y = this.p - y;
    return { x, y };
  }

  yBit(P) { return Number(P.y & 1n); }
}

// ── y^2 + xy = x^3 + ax^2 + b over GF(2^m), López-Dahab coordinates
// (x = X/Z, y = Y/Z^2) ──

const spread = [];
for (let i = 0; i < 16; i++) {
  let v = 0;
  for (let j = 0; j < 4; j++) if (i & (1 << j)) v |= 1 << (2 * j);
  spread.push(v.toString(16).padStart(2, '0'));
}

class BinaryCurve {
  constructor(f) {
    const [m, ...ks] = f[0].slice(1).split(',').map(Number);
    this.deg = m;
    this.M = BigInt(m);
    this.mask = (1n << this.M) - 1n;
    this.ks = ks.map(BigInt);
    this.poly = (1n << this.M) | 1n;
    for (const k of this.ks) this.poly |= 1n << k;
    this.a = big(f[1]);
    this.b = big(f[2]);
    this.fieldBytes = Math.ceil(m / 8);
    const g = f[3], half = g.length / 2;
    this.G = { x: big(g.slice(0, half)), y: big(g.slice(half)) };
    this.n = big(f[4]);
    this.h = big(f[5]);
  }

  red(a) {
    while (a >> this.M) {
      const t = a >> this.M;
      a = (a & this.mask) ^ t;
      for (const k of this.ks) a ^= t << k;
    }
    return a;
  }

  mul(a, b) {
    if (a === 0n || b === 0n) return 0n;
    const T = [0n, a];
    for (let i = 2; i < 16; i++) T.push(i & 1 ? T[i - 1] ^ a : T[i >> 1] << 1n);
    const s = b.toString(16);
    let r = 0n;
    for (let i = 0; i < s.length; i++) r = (r << 4n) ^ T[parseInt(s[i], 16)];
    return this.red(r);
  }

  sqr(a) {
    if (a === 0n) return 0n;
    const s = a.toString(16);
    let out = '';
    for (let i = 0; i < s.length; i++) out += spread[parseInt(s[i], 16)];
    return this.red(big(out));
  }

  inv(a) {
    let u = a, v = this.poly, g1 = 1n, g2 = 0n;
    let du = bitLen(u), dv = bitLen(v);
    while (u !== 1n) {
      if (u === 0n) return 0n;
      let j = du - dv;
      if (j < 0) {
        [u, v] = [v, u];
        [g1, g2] = [g2, g1];
        [du, dv] = [dv, du];
        j = -j;
      }
      u ^= v << BigInt(j);
      g1 ^= g2 << BigInt(j);
      du = bitLen(u);
    }
    return this.red(g1);
  }

  mulA(x) { return this.a === 0n ? 0n : this.a === 1n ? x : this.mul(this.a, x); }

  mulB(x) { return this.b === 1n ? x : this.mul(this.b, x); }

  inField(v) { return v >= 0n && v <= this.mask; }

  onCurve(P) {
    const { x, y } = P;
    if (!this.inField(x) || !this.inField(y)) return false;
    const x2 = this.sqr(x);
    return (this.sqr(y) ^ this.mul(x, y) ^ this.mul(x2, x) ^ this.mulA(x2) ^ this.b) === 0n;
  }

  dbl(P) {
    const [X, Y, Z] = P;
    if (Z === 0n || X === 0n) return [1n, 0n, 0n];
    const X2 = this.sqr(X), Z2 = this.sqr(Z);
    const Z3 = this.mul(X2, Z2);
    const bZ4 = this.mulB(this.sqr(Z2));
    const X3 = this.sqr(X2) ^ bZ4;
    return [X3, this.mul(bZ4, Z3) ^ this.mul(X3, this.mulA(Z3) ^ this.sqr(Y) ^ bZ4), Z3];
  }

  addMixed(P, q) {
    const [X1, Y1, Z1] = P;
    if (Z1 === 0n) return [q.x, q.y, 1n];
    const Z1sq = this.sqr(Z1);
    const A = this.mul(q.y, Z1sq) ^ Y1;
    const B = this.mul(q.x, Z1) ^ X1;
    if (B === 0n) return A === 0n ? this.dbl([q.x, q.y, 1n]) : [1n, 0n, 0n];
    const C = this.mul(Z1, B);
    const D = this.mul(this.sqr(B), C ^ this.mulA(Z1sq));
    const Z3 = this.sqr(C);
    const E = this.mul(A, C);
    const X3 = this.sqr(A) ^ D ^ E;
    const F = X3 ^ this.mul(q.x, Z3);
    const G = this.mul(q.x ^ q.y, this.sqr(Z3));
    return [X3, this.mul(E ^ Z3, F) ^ G, Z3];
  }

  affine(P) {
    const [X, Y, Z] = P;
    if (Z === 0n) return null;
    const zi = this.inv(Z);
    return { x: this.mul(X, zi), y: this.mul(Y, this.sqr(zi)) };
  }

  // z with z^2 + z = beta, or null.
  solveQuad(beta) {
    if (beta === 0n) return 0n;
    let z;
    if (this.deg & 1) {
      z = beta;
      for (let i = 1; i <= (this.deg - 1) / 2; i++) z = this.sqr(this.sqr(z)) ^ beta;
    } else {
      for (let tries = 0; ; tries++) {
        if (tries > 64) return null;
        const tau = randomBelow(this.mask + 1n);
        let w = tau;
        z = 0n;
        for (let i = 1; i < this.deg; i++) {
          const w2 = this.sqr(w);
          z = this.sqr(z) ^ this.mul(w2, beta);
          w = w2 ^ tau;
        }
        if (w !== 0n) break;
      }
    }
    return (this.sqr(z) ^ z) === beta ? z : null;
  }

  decompress(x, bit) {
    if (!this.inField(x)) return null;
    if (x === 0n) {
      if (bit) return null;
      let y = this.b;
      for (let i = 1; i < this.deg; i++) y = this.sqr(y);
      return { x, y };
    }
    const beta = x ^ this.a ^ this.mul(this.b, this.inv(this.sqr(x)));
    let z = this.solveQuad(beta);
    if (z === null) return null;
    if (Number(z & 1n) !== bit) z ^= 1n;
    return { x, y: this.mul(x, z) };
  }

  yBit(P) { return P.x === 0n ? 0 : Number(this.mul(P.y, this.inv(P.x)) & 1n); }

  // k x P by López and Dahab's Montgomery ladder (x and Z only, y found at
  // the end); P with x = 0 is not for it.
  ladder(k, P) {
    const { x, y } = P;
    if (nx.gf2mLadder) {
      // The same in C++ (src/core/nxsh_crypto.cpp), some fifty times faster.
      const r = nx.gf2mLadder(this.deg, this.ks.map(Number), this.a.toString(16), this.b.toString(16),
                              k.toString(16), x.toString(16), y.toString(16));
      return r && { x: big(r[0]), y: big(r[1]) };
    }
    let X1 = x, Z1 = 1n, Z2 = this.sqr(x), X2 = this.sqr(Z2) ^ this.b;
    const madd = (Xa, Za, Xb, Zb) => {
      const a = this.mul(Xa, Zb), b = this.mul(Za, Xb);
      const Z = this.sqr(a ^ b);
      return [this.mul(x, Z) ^ this.mul(a, b), Z];
    };
    const mdbl = (X, Z) => {
      const X2_ = this.sqr(X), Z2_ = this.sqr(Z);
      return [this.sqr(X2_) ^ this.mulB(this.sqr(Z2_)), this.mul(X2_, Z2_)];
    };
    for (let i = bitLen(k) - 2; i >= 0; i--) {
      if ((k >> BigInt(i)) & 1n) {
        [X1, Z1] = madd(X1, Z1, X2, Z2);
        [X2, Z2] = mdbl(X2, Z2);
      } else {
        [X2, Z2] = madd(X2, Z2, X1, Z1);
        [X1, Z1] = mdbl(X1, Z1);
      }
    }
    if (Z1 === 0n) return null;
    if (Z2 === 0n) return { x, y: x ^ y };
    const T = this.mul(Z1, Z2);
    const inv = this.inv(this.mul(x, T));
    const x3 = this.mul(this.mul(X1, this.mul(x, Z2)), inv);
    const A = this.mul(X1 ^ this.mul(x, Z1), X2 ^ this.mul(x, Z2)) ^ this.mul(this.sqr(x) ^ y, T);
    return { x: x3, y: this.mul(this.mul(x ^ x3, A), inv) ^ y };
  }
}

const built = new Map();
function curveOf(name) {
  let c = built.get(name);
  if (!c) {
    const f = fields.get(name);
    c = f[0][0] === 'p' ? new PrimeCurve(f) : new BinaryCurve(f);
    built.set(name, c);
  }
  return c;
}

const byId = (id) => curves[id - ID_BASE];

// k x P (affine, or null for the point at infinity).
function mul(c, k, P) {
  if (!P || k === 0n) return null;
  if (c instanceof BinaryCurve && P.x !== 0n) return c.ladder(k, P);
  let R = [1n, 1n, 0n];
  for (let i = bitLen(k) - 1; i >= 0; i--) {
    R = c.dbl(R);
    if ((k >> BigInt(i)) & 1n) R = c.addMixed(R, P);
  }
  return c.affine(R);
}

function add(c, P, Q) {
  if (!P) return Q;
  if (!Q) return P;
  return c.affine(c.addMixed([P.x, P.y, 1n], Q));
}

const toHex = (v, n) => v.toString(16).padStart(2 * n, '0');

// A point written as SEC1 says: form 4 (uncompressed), 2 (compressed) or 6
// (hybrid).
function encodePoint(c, P, form = 4) {
  const n = c.fieldBytes;
  if (form === 2) return Buffer.from(toHex(2 + c.yBit(P), 1) + toHex(P.x, n), 'hex');
  const lead = form === 6 ? 6 + c.yBit(P) : 4;
  return Buffer.from(toHex(lead, 1) + toHex(P.x, n) + toHex(P.y, n), 'hex');
}

// A point on the curve from any form, or null.
function decodePoint(c, buf) {
  const n = c.fieldBytes;
  if (!buf || buf.length < 1) return null;
  const t = buf[0];
  const num = (i) => big(Buffer.from(buf.subarray(1 + i * n, 1 + (i + 1) * n)).toString('hex') || '0');
  let P;
  if (t === 2 || t === 3) {
    if (buf.length !== 1 + n) return null;
    P = c.decompress(num(0), t & 1);
  } else if (t === 4 || t === 6 || t === 7) {
    if (buf.length !== 1 + 2 * n) return null;
    P = { x: num(0), y: num(1) };
    if (!c.onCurve(P)) return null;
    if (t !== 4 && c.yBit(P) !== (t & 1)) return null;
  } else {
    return null;
  }
  return P && c.onCurve(P) ? P : null;
}

// ── what nx.ecMul, nx.ecPoint and nx.pkGenEc do for Mbed TLS's curves ──

function ecMul(id, scalar, point) {
  const e = byId(id);
  if (!e) return -1;
  const c = curveOf(e.name);
  const k = big(Buffer.from(scalar).toString('hex') || '0');
  if (k === 0n || k >= c.n) return -1;
  let P = c.G;
  if (point !== null && point !== undefined) {
    P = decodePoint(c, Buffer.from(point));
    if (!P) return -1;
  }
  const R = mul(c, k, P);
  return R ? abOf(encodePoint(c, R)) : -1;
}

// The point again in a form (true: compressed, false: uncompressed, or
// 2, 4, 6), or -1.
function ecPoint(id, point, form) {
  const e = byId(id);
  if (!e) return -1;
  const c = curveOf(e.name);
  const P = decodePoint(c, Buffer.from(point));
  if (!P) return -1;
  return abOf(encodePoint(c, P, form === true ? 2 : form === false ? 4 : form));
}

// A compressed point on P-224 or secp224k1, uncompressed, or null.
function decompressNative(group, point) {
  const name = nativeNames[group];
  if (!name || !point || (point[0] !== 2 && point[0] !== 3)) return null;
  const c = curveOf(name);
  const P = decodePoint(c, Buffer.from(point));
  return P && encodePoint(c, P);
}

const abOf = (b) => b.buffer.slice(b.byteOffset, b.byteOffset + b.length);

const OID_EC = '1.2.840.10045.2.1';

let keyobj;
const ossl = (...a) => (keyobj ??= require('internal/crypto_keyobj')).osslError(...a);
const missingOid = () => ossl('1C8000D1', 'Provider routines', 'missing OID', 'ERR_OSSL_MISSING_OID');

// ── keys ──

class EcKey {
  constructor(e, d, Q) {
    this._e = e;
    this._c = curveOf(e.name);
    this._d = d;
    this._q = Q;
  }

  info() {
    return { type: 'ec', bits: bitLen(this._c.n), group: this._e.id, private: this._d !== null };
  }

  _dBytes() { return Buffer.from(toHex(this._d, Math.ceil(bitLen(this._c.n) / 8)), 'hex'); }

  der(kind) {
    if (kind === 'private') {
      if (this._d === null) return null;
      if (!this._e.oid) {
        throw ossl('080000A7', 'elliptic curve routines', 'missing OID', 'ERR_OSSL_EC_MISSING_OID');
      }
      return abOf(der.seq(der.int(1), der.octets(this._dBytes()), der.ctx(0, der.oidBytes(this._e.oid)),
                          der.ctx(1, der.bits(encodePoint(this._c, this._q)))));
    }
    if (kind === 'spki') {
      if (!this._e.oid) throw missingOid();
      return abOf(der.seq(der.seq(der.oidBytes(OID_EC), der.oidBytes(this._e.oid)),
                          der.bits(encodePoint(this._c, this._q))));
    }
    return null;
  }

  ec() {
    const o = { group: this._e.id, point: abOf(encodePoint(this._c, this._q)) };
    if (this._d !== null) o.d = abOf(this._dBytes());
    return o;
  }

  publicKey() { return new EcKey(this._e, null, this._q); }

  check() {
    const c = this._c, Q = this._q;
    if (!Q || !c.onCurve(Q) || mul(c, c.n, Q) !== null) return -1;
    if (this._d !== null) {
      if (this._d <= 0n || this._d >= c.n) return -1;
      const R = mul(c, this._d, c.G);
      if (!R || R.x !== Q.x || R.y !== Q.y) return -1;
    }
    return 0;
  }

  equals(o) {
    return o instanceof EcKey && o._e.id === this._e.id && o._q.x === this._q.x && o._q.y === this._q.y &&
      o._d === this._d;
  }

  // ECDSA with a random k, the signature in DER.
  sign(md, hash) {
    if (this._d === null) return -1;
    // OpenSSL cannot sign on the Oakley curves (they have no OID).
    if (!this._e.oid) {
      throw ossl('08080003', 'elliptic curve routines', 'BN lib', 'ERR_OSSL_EC_BN_LIB');
    }
    const c = this._c, n = c.n;
    const e = truncHash(hash, n);
    for (;;) {
      const k = randomBelow(n - 1n) + 1n;
      const R = mul(c, k, c.G);
      if (!R) continue;
      const r = R.x % n;
      if (r === 0n) continue;
      const s = mod(modInv(k, n) * (e + r * this._d), n);
      if (s === 0n) continue;
      return abOf(der.seq(der.int(bigBytes(r)), der.int(bigBytes(s))));
    }
  }

  verify(md, hash, sig) {
    const c = this._c, n = c.n;
    let r, s;
    try {
      const b = Buffer.from(sig);
      const [re, se, ...more] = der.children(b, der.whole(b, 0x30));
      if (more.length) return false;
      r = big(Buffer.from(der.uint(b, re)).toString('hex'));
      s = big(Buffer.from(der.uint(b, se)).toString('hex'));
      // Only DER as OpenSSL writes it.
      if (!Buffer.from(der.seq(der.int(bigBytes(r)), der.int(bigBytes(s)))).equals(b)) return false;
    } catch {
      return false;
    }
    if (r <= 0n || r >= n || s <= 0n || s >= n) return false;
    const w = modInv(s, n);
    const e = truncHash(hash, n);
    const X = add(c, mul(c, mod(e * w, n), c.G), mul(c, mod(r * w, n), this._q));
    return X !== null && X.x % n === r;
  }
}

const bigBytes = (v) => Buffer.from(toHex(v, Math.max(1, Math.ceil(bitLen(v) / 8))), 'hex');

// The hash as a number of the order's bits, its leftmost ones (SEC 1).
function truncHash(hash, n) {
  const h = Buffer.from(hash);
  let e = h.length ? big(h.toString('hex')) : 0n;
  const extra = h.length * 8 - bitLen(n);
  if (extra > 0) e >>= BigInt(extra);
  return e;
}

function pkGenEc(id) {
  const e = byId(id);
  if (!e) return -1;
  const c = curveOf(e.name);
  const d = randomBelow(c.n - 1n) + 1n;
  return new EcKey(e, d, mul(c, d, c.G));
}

// pkEc(group, d, point): a key from its numbers, or -1.
function pkEc(id, d, point) {
  const e = byId(id);
  if (!e) return -1;
  const c = curveOf(e.name);
  const dv = d === null || d === undefined ? null : big(Buffer.from(d).toString('hex') || '0');
  let Q = point === null || point === undefined ? null : decodePoint(c, Buffer.from(point));
  if (dv !== null) {
    if (dv <= 0n || dv >= c.n) return -1;
    // The point as given (a mismatch is for check() to find), else made.
    Q ??= mul(c, dv, c.G);
  }
  if (!Q) return -1;
  return new EcKey(e, dv, Q);
}

const byOid = (oid) => curves.find((c) => c.oid === oid);

// A key on one of these curves from DER (SPKI for 'public'; PKCS#8 or SEC1
// for 'private'), or null.
function parse(buf, kind) {
  try {
    buf = Buffer.from(buf);
    const top = der.whole(buf, 0x30);
    const f = der.children(buf, top);
    if (kind === 'public') {
      if (f.length !== 2 || f[1].tag !== 0x03) return null;
      const alg = der.children(buf, der.expect(f[0], 0x30));
      if (der.oid(buf, alg[0]) !== OID_EC || !alg[1] || alg[1].tag !== 0x06) return null;
      const e = byOid(der.oid(buf, alg[1]));
      if (!e) return null;
      const r = pkEc(e.id, null, der.content(buf, f[1]).subarray(1));
      return r === -1 ? null : r;
    }
    if (f[0].tag !== 0x02) return null;
    if (f[1] && f[1].tag === 0x30) {
      const alg = der.children(buf, f[1]);
      if (der.oid(buf, alg[0]) !== OID_EC || !alg[1] || alg[1].tag !== 0x06) return null;
      const e = byOid(der.oid(buf, alg[1]));
      return e ? sec1(der.content(buf, der.expect(f[2], 0x04)), e) : null;
    }
    return sec1(buf, null);
  } catch {
    return null;
  }
}

function sec1(buf, e) {
  const f = der.children(buf, der.whole(buf, 0x30));
  if (der.small(buf, f[0]) !== 1) return null;
  const d = der.content(buf, der.expect(f[1], 0x04));
  let point = null;
  for (const x of f.slice(2)) {
    if (x.tag === 0xa0) {
      const o = der.children(buf, x)[0];
      if (!o || o.tag !== 0x06) return null;
      const named = byOid(der.oid(buf, o));
      if (!named || (e && named !== e)) return null;
      e = named;
    } else if (x.tag === 0xa1) {
      point = der.content(buf, der.expect(der.children(buf, x)[0], 0x03)).subarray(1);
    }
  }
  if (!e) return null;
  const r = pkEc(e.id, d, point);
  return r === -1 ? null : r;
}

module.exports = { curves, ecMul, ecPoint, pkGenEc, pkEc, parse, decompressNative, EcKey };
