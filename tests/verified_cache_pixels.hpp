#pragma once
// Opt-in private-desktop fixture. Supplied PNG bytes are the only CPU image
// input. This path cannot initialize OS capture or run on the input desktop.

struct PrivateFilePixels {
    unsigned width{},height{};
    std::vector<std::byte> bytes;
};
PrivateFilePixels private_file_pixels(const wchar_t* path) {
    const auto factory=winrt::create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    winrt::check_hresult(factory->CreateDecoderFromFilename(path,nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,decoder.put()));
    GUID type{};winrt::check_hresult(decoder->GetContainerFormat(&type));
    if(type!=GUID_ContainerFormatPng)throw std::invalid_argument("PNG fixture required.");
    winrt::com_ptr<IWICBitmapFrameDecode> frame;winrt::check_hresult(decoder->GetFrame(0,frame.put()));
    PrivateFilePixels result;winrt::check_hresult(frame->GetSize(&result.width,&result.height));
    if(!result.width || !result.height || result.width>8192 || result.height>8192 ||
       std::uint64_t(result.width)*result.height>64*1024*1024)throw std::invalid_argument("Private file exceeds its image bound.");
    winrt::com_ptr<IWICFormatConverter> converted;winrt::check_hresult(factory->CreateFormatConverter(converted.put()));
    winrt::check_hresult(converted->Initialize(frame.get(),GUID_WICPixelFormat32bppBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom));
    result.bytes.resize(std::size_t(result.width)*result.height*4);
    winrt::check_hresult(converted->CopyPixels(nullptr,result.width*4,static_cast<UINT>(result.bytes.size()),reinterpret_cast<BYTE*>(result.bytes.data())));
    return result;
}
