#pragma once

struct ID3D12Device;

namespace AgilitySDK
{
    // device를 만들기 전에 요청한 런타임 정보를 로그로 남기고, D3D12/ 폴더에
    // D3D12Core.dll이 있는지 확인한다.
    bool CheckRuntimeFiles();

    // 실제 device에서 로드된 런타임이 요청한 버전이고 D3D12/ 폴더에서 왔는지 확인하고 로그로 남긴다.
    bool VerifyLoadedRuntime(ID3D12Device* device);
}
